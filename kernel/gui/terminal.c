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
#include "terminal.h"
#include "smp.h"
#include "sched_plan.h"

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
    add_to_queue(proc);
    terminal_puts("Started PID ");
    terminal_putnum((uint64_t)proc->id);
    terminal_putc('\n');
}

static void cmd_ps(void) {
    int any = 0;
    if (current_process && current_process->state == TASK_RUNNING) {
        terminal_puts("  PID "); terminal_putnum((uint64_t)current_process->id); terminal_puts("  running\n");
        any = 1;
    }
    for (process_t* p = ready_queue; p; p = p->next) {
        terminal_puts("  PID "); terminal_putnum((uint64_t)p->id); terminal_puts("  ready\n");
        any = 1;
    }
    if (!any) terminal_puts("  No user tasks. Kernel idle.\n");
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
        terminal_puts("  LAPIC "); terminal_putnum(cpus[i].lapic_id);
        if (i == 0) {
            terminal_puts("  boot CPU: GUI, IRQs\n");
        } else if (cpus[i].online) {
            terminal_puts("  ticks "); terminal_putnum(cpus[i].ticks); terminal_putc('\n');
        } else {
            terminal_puts("  offline\n");
        }
    }

    // What the Tablely planner would do with today's user tasks
    uint64_t ap_mask = smp_ap_mask();
    process_t* tasks[8];
    int n = 0;
    if (current_process && current_process->state == TASK_RUNNING) tasks[n++] = current_process;
    for (process_t* p = ready_queue; p && n < 8; p = p->next) tasks[n++] = p;
    if (n == 0) {
        terminal_puts("Plan: no user tasks, cores ");
        terminal_put_mask(ap_mask); terminal_puts(" idle\n");
        return;
    }
    cpu_demand_t demands[8];
    uint32_t counts[8];
    uint64_t masks[8];
    for (int i = 0; i < n; i++) { demands[i].min = 0; demands[i].cap = 0; demands[i].weight = 1; }
    uint32_t aps = 0;
    for (uint64_t m = ap_mask; m; m &= m - 1) aps++;
    sched_share_cpus(aps, demands, n, counts);
    sched_pick_cpus(ap_mask, counts, NULL, masks, n);
    for (int i = 0; i < n; i++) {
        terminal_puts("Plan: PID "); terminal_putnum((uint64_t)tasks[i]->id);
        terminal_puts(" -> cores "); terminal_put_mask(masks[i]); terminal_putc('\n');
    }
}

static void cmd_help(void) {
    terminal_puts("Commands:\n");
    terminal_puts("  help        show this list\n");
    terminal_puts("  ls          list files on disk\n");
    terminal_puts("  cat FILE    print a text file\n");
    terminal_puts("  run FILE    start an ELF program\n");
    terminal_puts("  ps          list user tasks\n");
    terminal_puts("  mem         memory usage\n");
    terminal_puts("  cpus        CPU cores and core plan\n");
    terminal_puts("  uptime      time since boot\n");
    terminal_puts("  echo TEXT   print text\n");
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
    } else if (str_eq(line, "mem")) {
        cmd_mem();
    } else if (str_eq(line, "cpus")) {
        cmd_cpus();
    } else if (str_eq(line, "uptime")) {
        terminal_puts("Uptime: "); terminal_putnum(timer_ticks / 18);
        terminal_puts(" s ("); terminal_putnum(timer_ticks); terminal_puts(" ticks)\n");
    } else if (str_eq(line, "echo")) {
        terminal_puts(arg); terminal_putc('\n');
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
