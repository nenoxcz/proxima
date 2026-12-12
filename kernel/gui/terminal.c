#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "fb.h"
#include "fat32.h"
#include "idt.h"
#include "sched.h"
#include "gui.h"
#include "syscall.h"
#include "terminal.h"
#include "syscall.h"
#include "smp.h"
#include "spinlock.h"
#include "bcache.h"
#include "fcache.h"

// --- GUI Terminal with a small built-in shell ---
#define TERM_COLS 52
#define TERM_ROWS 21
#define TERM_INPUT_MAX 64
#define TERM_LINE_HEIGHT 12

static char term_buf[TERM_ROWS][TERM_COLS + 1];
static int term_row = 0;
static int term_col = 0;
static char term_input[TERM_INPUT_MAX + 1];
static int term_input_len = 0;

static void term_newline(void) {
    term_col = 0;
    term_row++;
    if (term_row >= TERM_ROWS) {
        for (int r = 1; r < TERM_ROWS; r++) {
            memcpy(term_buf[r - 1], term_buf[r], TERM_COLS + 1);
        }
        memset(term_buf[TERM_ROWS - 1], 0, TERM_COLS + 1);
        term_row = TERM_ROWS - 1;
    }
}

void terminal_putc(char c) {
    if (c == '\n') { term_newline(); return; }
    if (c == '\r') return;
    if (c == '\b') {
        if (term_col > 0) {
            term_col--;
            term_buf[term_row][term_col] = 0;
        }
        return;
    }
    if (c == '\t') c = ' ';
    if (c < 32 || c > 126) c = '?';
    if (term_col >= TERM_COLS) term_newline();
    term_buf[term_row][term_col++] = c;
    term_buf[term_row][term_col] = 0;
}

void terminal_puts(const char* s) {
    while (s && *s) terminal_putc(*s++);
}

// Text from programs on other cores waits here until core 0 draws it
#define TERM_INBOX_SIZE 2048
static char term_inbox[TERM_INBOX_SIZE];
static volatile uint32_t inbox_head = 0, inbox_tail = 0;
spinlock_t inbox_lock = SPINLOCK_INIT;

void terminal_post(const char* s) {
    uint64_t fl = spin_lock_irqsave(&inbox_lock);
    while (s && *s) {
        uint32_t next = (inbox_head + 1) % TERM_INBOX_SIZE;
        if (next == inbox_tail) break; // full: drop the rest
        term_inbox[inbox_head] = *s++;
        inbox_head = next;
    }
    spin_unlock_irqrestore(&inbox_lock, fl);
}

void terminal_drain(void) {
    if (inbox_head == inbox_tail) return;
    uint64_t fl = spin_lock_irqsave(&inbox_lock);
    while (inbox_tail != inbox_head) {
        terminal_putc(term_inbox[inbox_tail]);
        inbox_tail = (inbox_tail + 1) % TERM_INBOX_SIZE;
    }
    spin_unlock_irqrestore(&inbox_lock, fl);
}

static void terminal_putnum(uint64_t v) {
    char tmp[24];
    int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v > 0) { tmp[i++] = '0' + (v % 10); v /= 10; }
    while (i > 0) terminal_putc(tmp[--i]);
}

static void terminal_prompt(void) {
    terminal_puts("proxima> ");
}

static int str_eq(const char* a, const char* b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

static char to_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

// Split "hello.elf" into FAT 8.3 parts ("HELLO", "ELF")
static int parse_83(const char* path, char name[9], char ext[4]) {
    for (int i = 0; i < 9; i++) name[i] = 0;
    for (int i = 0; i < 4; i++) ext[i] = 0;
    while (*path == '/' || *path == '\\' || *path == ' ') path++;
    int idx = 0;
    while (*path && *path != '.' && *path != ' ' && idx < 8) name[idx++] = to_upper(*path++);
    while (*path && *path != '.' && *path != ' ') path++;
    if (*path == '.') {
        path++;
        idx = 0;
        while (*path && *path != ' ' && idx < 3) ext[idx++] = to_upper(*path++);
    }
    return name[0] != 0;
}

// --- Commands ---

static void ls_entry(const fat32_dirent_t* d, void* ctx) {
    (void)ctx;
    int n = 0;
    terminal_puts("  ");
    for (int j = 0; j < 8 && d->name[j] != ' '; j++) { terminal_putc(d->name[j]); n++; }
    if (d->ext[0] != ' ') {
        terminal_putc('.'); n++;
        for (int j = 0; j < 3 && d->ext[j] != ' '; j++) { terminal_putc(d->ext[j]); n++; }
    }
    while (n++ < 14) terminal_putc(' ');
    if (d->attr & 0x10) {
        terminal_puts("<DIR>");
    } else {
        terminal_putnum(d->file_size);
        terminal_puts(" B");
    }
    terminal_putc('\n');
}

static void cmd_ls(void) {
    if (!fat32_for_each_root_entry(ls_entry, NULL)) terminal_puts("Disk not ready.\n");
}

static void cmd_cat(const char* arg) {
    char name[9], ext[4];
    if (!parse_83(arg, name, ext)) { terminal_puts("Usage: cat FILE\n"); return; }
    uint32_t cluster = 0, size = 0;
    if (!fat32_find_file(name, ext, &cluster, &size)) { terminal_puts("File not found.\n"); return; }
    uint8_t* buf = (uint8_t*)kmalloc(size + 1);
    if (!buf) { terminal_puts("Out of memory.\n"); return; }
    uint32_t got = fat32_read_file(cluster, size, buf);
    uint32_t show = got > 2048 ? 2048 : got;
    for (uint32_t i = 0; i < show; i++) terminal_putc((char)buf[i]);
    if (show < size) terminal_puts("\n... (truncated)");
    terminal_putc('\n');
    kfree(buf);
}

static void cmd_run(const char* arg) {
    char name[9], ext[4];
    if (!parse_83(arg, name, ext)) { terminal_puts("Usage: run FILE.ELF\n"); return; }
    if (ext[0] == 0) { ext[0] = 'E'; ext[1] = 'L'; ext[2] = 'F'; }
    process_t* proc = spawn_elf_process(name, ext);
    if (!proc) { terminal_puts("Failed to load program.\n"); return; }
    sched_add(proc);
    terminal_puts("Started PID ");
    terminal_putnum((uint64_t)proc->id);
    terminal_putc('\n');
}

static void terminal_putpad(uint64_t v, int width) {
    char tmp[24];
    int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v > 0) { tmp[i++] = '0' + (v % 10); v /= 10; }
    for (int k = i; k < width; k++) terminal_putc(' ');
    while (i > 0) terminal_putc(tmp[--i]);
}

static void terminal_put_mask(uint64_t mask);

static void cmd_ps(void) {
    static sched_info_t info[16];
    int n = sched_snapshot(info, 16);
    if (n == 0) { terminal_puts("  No user tasks. Kernel idle.\n"); return; }
    terminal_puts(" PID NAME     STATE CPU NEED  USE CORES\n");
    for (int i = 0; i < n; i++) {
        sched_info_t* t = &info[i];
        terminal_putpad((uint64_t)t->id, 4); terminal_putc(' ');
        int len = 0;
        while (t->name[len]) terminal_putc(t->name[len++]);
        while (len++ < 9) terminal_putc(' ');
        const char* st = t->state == TASK_RUNNING ? "run  " :
                         t->state == TASK_SLEEPING ? "sleep" : "ready";
        terminal_puts(st);
        if (t->cpu < 0) terminal_puts("   -");
        else terminal_putpad((uint64_t)t->cpu, 4);
        terminal_putpad(t->demand, 4); terminal_putc('%');
        terminal_putpad(t->usage, 4); terminal_putc('%');
        terminal_putc(' ');
        terminal_put_mask(t->mask);
        if (t->dedicated) terminal_puts(" own");
        terminal_putc('\n');
    }
}

static void cmd_kill(const char* arg) {
    uint64_t pid = 0;
    if (!arg || !*arg) { terminal_puts("Usage: kill PID\n"); return; }
    while (*arg >= '0' && *arg <= '9') pid = pid * 10 + (uint64_t)(*arg++ - '0');
    if (sched_kill((int)pid)) {
        terminal_puts("Stopped PID "); terminal_putnum(pid); terminal_putc('\n');
    } else {
        terminal_puts("No such PID.\n");
    }
}

static void cmd_mem(void) {
    size_t total = pmm_total_page_count();
    size_t free = pmm_free_page_count();
    terminal_puts("RAM: ");
    terminal_putnum((total - free) / 256); terminal_puts(" / ");
    terminal_putnum(total / 256); terminal_puts(" MB used (");
    terminal_putnum(free / 256); terminal_puts(" MB free)\n");
}

static void terminal_put_mask(uint64_t mask) {
    int first = 1;
    for (int cpu = 0; cpu < 64; cpu++) {
        if (!(mask & (1ULL << cpu))) continue;
        if (!first) terminal_putc(',');
        terminal_putnum((uint64_t)cpu);
        first = 0;
    }
    if (first) terminal_puts("none");
}

static void cmd_cpus(void) {
    terminal_puts("CPUs: "); terminal_putnum((uint64_t)cpus_online);
    terminal_puts(" of "); terminal_putnum((uint64_t)cpu_count); terminal_puts(" online\n");
    for (int i = 0; i < cpu_count; i++) {
        terminal_puts("  CPU"); terminal_putnum((uint64_t)i);
        if (!cpus[i].online) { terminal_puts("  offline\n"); continue; }
        terminal_puts("  busy"); terminal_putpad(cpus[i].load, 4); terminal_putc('%');
        terminal_puts("  irq/s"); terminal_putpad(cpus[i].irq_rate, 4);
        int pid = cpus[i].current_pid;
        if (pid) { terminal_puts("  PID "); terminal_putnum((uint64_t)pid); }
        else terminal_puts("  idle");
        if (i == 0 && cpu_count > 1) terminal_puts("  (GUI, IRQs)");
        terminal_putc('\n');
    }
    uint64_t shared, spawn;
    sched_plan_info(&shared, &spawn);
    terminal_puts("Hail Mary: shared cores "); terminal_put_mask(shared);
    terminal_puts(", new programs go to "); terminal_put_mask(spawn); terminal_putc('\n');
}

// Each named lock: times taken, times a core had to wait, and the average
// wait in TSC cycles. `locks reset` zeroes them before a measurement.
static void locks_out(const char* s) {
    terminal_puts(s);
    write_serial(s);   // so a test run can read the numbers from the log
}

static void locks_num(uint64_t v, int width) {
    char tmp[24], out[32];
    int i = 0, n = 0;
    if (v == 0) tmp[i++] = '0';
    while (v > 0) { tmp[i++] = (char)('0' + v % 10); v /= 10; }
    for (int k = i; k < width; k++) out[n++] = ' ';
    while (i > 0) out[n++] = tmp[--i];
    out[n] = 0;
    locks_out(out);
}

// Each named lock: times taken, times a core had to wait, and the average
// wait in TSC cycles. `locks reset` zeroes them before a measurement.
static void cmd_locks(const char* arg) {
    if (str_eq(arg, "reset")) {
        lockstat_reset();
        terminal_puts("Lock counters zeroed.\n");
        return;
    }
    const lockstat_entry_t* e;
    int n = lockstat_list(&e);
    locks_out("LOCK      TAKEN   WAITED  AVG WAIT\n");
    for (int i = 0; i < n; i++) {
        spinlock_t* l = e[i].lock;
        uint64_t taken = l->acquired, waited = l->contended;
        char name[8];
        int len = 0;
        while (e[i].name[len] && len < 6) { name[len] = e[i].name[len]; len++; }
        while (len < 6) name[len++] = ' ';
        name[len] = 0;
        locks_out(name);
        locks_num(taken, 9);
        locks_num(waited, 9);
        locks_num(waited ? l->wait_cycles / waited : 0, 10);
        locks_out("\n");
    }
    // The lock-free caches that took the disk off the hot paths
    uint64_t h, m, held;
    bcache_stats(&h, &m, &held);
    locks_out("sector cache: ");
    locks_num(held, 1); locks_out(" held, ");
    locks_num(h, 1); locks_out(" hits, ");
    locks_num(m, 1); locks_out(" misses\n");
    fcache_stats(&h, &m, &held);
    locks_out("file cache: ");
    locks_num(h, 1); locks_out(" files, ");
    locks_num(m, 1); locks_out(" pages, ");
    locks_num(held, 1); locks_out(" hits\n");
    // Idle Hop and lazy FPU, summed over all cores
    uint64_t zh = 0, zm = 0, zs = 0, ft = 0, ck = 0;
    for (int i = 0; i < cpu_count && i < SMP_MAX_CPUS; i++) {
        zh += cpus[i].zero_hits; zm += cpus[i].zero_misses;
        zs += cpus[i].zero_mag_n; ft += cpus[i].fpu_traps;
        ck += cpus[i].cr3_kept;
    }
    locks_out("zeroed pages: ");
    locks_num(zs, 1); locks_out(" ready, ");
    locks_num(zh, 1); locks_out(" used, ");
    locks_num(zm, 1); locks_out(" zeroed on demand\n");
    locks_out("FPU loads on first use: ");
    locks_num(ft, 1); locks_out("\n");
    locks_out("address space kept on wake: ");
    locks_num(ck, 1); locks_out("\n");
}

static void cmd_help(void) {
    terminal_puts("Commands:\n");
    terminal_puts("  help        show this list\n");
    terminal_puts("  ls          list files on disk\n");
    terminal_puts("  cat FILE    print a text file\n");
    terminal_puts("  run FILE    start an ELF program\n");
    terminal_puts("  ps          list programs and their cores\n");
    terminal_puts("  kill PID    stop a program\n");
    terminal_puts("  mem         memory usage\n");
    terminal_puts("  cpus        CPU cores and the Hail Mary plan\n");
    terminal_puts("  locks       how often cores waited on each lock\n");
    terminal_puts("  uptime      time since boot\n");
    terminal_puts("  echo TEXT   print text\n");
    terminal_puts("  serial on   copy program output to the serial port\n");
    terminal_puts("  ver         system version\n");
    terminal_puts("  clear       clear the screen\n");
}

static void terminal_execute(char* line) {
    while (*line == ' ') line++;
    char* arg = line;
    while (*arg && *arg != ' ') arg++;
    if (*arg) { *arg++ = 0; while (*arg == ' ') arg++; }

    if (line[0] == 0) {
        return;
    } else if (str_eq(line, "help")) {
        cmd_help();
    } else if (str_eq(line, "clear")) {
        memset(term_buf, 0, sizeof(term_buf));
        term_row = 0;
        term_col = 0;
    } else if (str_eq(line, "ls") || str_eq(line, "dir")) {
        cmd_ls();
    } else if (str_eq(line, "cat")) {
        cmd_cat(arg);
    } else if (str_eq(line, "run")) {
        cmd_run(arg);
    } else if (str_eq(line, "ps")) {
        cmd_ps();
    } else if (str_eq(line, "kill")) {
        cmd_kill(arg);
    } else if (str_eq(line, "mem")) {
        cmd_mem();
    } else if (str_eq(line, "cpus")) {
        cmd_cpus();
    } else if (str_eq(line, "locks")) {
        cmd_locks(arg);
    } else if (str_eq(line, "uptime")) {
        uint64_t ms = sched_now_ms();
        terminal_puts("Uptime: "); terminal_putnum(ms / 1000); terminal_putc('.');
        terminal_putc((char)('0' + ms / 100 % 10)); terminal_putc((char)('0' + ms / 10 % 10));
        terminal_putc((char)('0' + ms % 10));
        terminal_puts(" s ("); terminal_putnum(timer_ticks); terminal_puts(" PIT ticks)\n");
        write_serial("[Term] uptime ms "); write_serial_hex(ms);
        write_serial(" ticks "); write_serial_hex(timer_ticks); write_serial("\n");
    } else if (str_eq(line, "echo")) {
        terminal_puts(arg); terminal_putc('\n');
    } else if (str_eq(line, "serial")) {
        if (str_eq(arg, "on")) syscall_serial_echo = 1;
        else if (str_eq(arg, "off")) syscall_serial_echo = 0;
        terminal_puts("Program output to serial: ");
        terminal_puts(syscall_serial_echo ? "on\n" : "off\n");
    } else if (str_eq(line, "ver")) {
        terminal_puts("Proxima OS V2 (x86-64, UEFI)\n");
    } else {
        terminal_puts("Unknown command: "); terminal_puts(line);
        terminal_puts("\nType 'help' for a list.\n");
    }
}

// Called by the keyboard driver for every typed character
void terminal_on_char(char c) {
    if (c == '\n') {
        terminal_putc('\n');
        term_input[term_input_len] = 0;
        write_serial("[Term] > "); write_serial(term_input); write_serial("\n");
        terminal_execute(term_input);
        term_input_len = 0;
        terminal_prompt();
    } else if (c == '\b') {
        if (term_input_len > 0) {
            term_input_len--;
            terminal_putc('\b');
        }
    } else if (term_input_len < TERM_INPUT_MAX) {
        term_input[term_input_len++] = c;
        terminal_putc(c);
    }
    graphics_compose();
}

void terminal_init(void) {
    memset(term_buf, 0, sizeof(term_buf));
    term_row = 0;
    term_col = 0;
    term_input_len = 0;
    terminal_puts("Proxima OS V2 terminal. Type 'help'.\n");
    terminal_prompt();
}

void draw_terminal_content(struct window* win) {
    int cx = win->x + 8;
    int cy = win->y + 30;
    for (int r = 0; r < TERM_ROWS; r++) {
        if (term_buf[r][0]) draw_string(term_buf[r], cx, cy + r * TERM_LINE_HEIGHT, 0xD8F5D8, 1);
    }
    // Blinking block cursor (about 0.5 s period at the 18.2 Hz PIT rate)
    if ((timer_ticks / 9) % 2 == 0) {
        draw_fill_rect(cx + term_col * 8, cy + term_row * TERM_LINE_HEIGHT, 8, 9, 0x7CFC7C);
    }
}
