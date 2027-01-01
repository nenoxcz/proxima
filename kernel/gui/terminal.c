#include "handle.h"
#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "fb.h"
#include "headless.h"
#include "px_cold.h"
#include "desk.h"
#include "fat32.h"
#include "fcrypt.h"
#include "fatname.h"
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
#include "rtc.h"
#include "cpu.h"
#include "lapic.h"
#include "pci.h"
#include "net.h"
#include "e1000.h"
#include "ahci.h"
#include "acpi.h"
#include "users.h"

// --- GUI Terminal with a small built-in shell ---
#define TERM_COLS 52
#define TERM_ROWS 21
#define TERM_INPUT_MAX 120
#define TERM_LINE_HEIGHT 12

static char term_buf[TERM_ROWS][TERM_COLS + 1];
static int term_row = 0;
static int term_col = 0;
static char term_input[TERM_INPUT_MAX + 1];
static int term_input_len = 0;

// No screen (headless): what the screen would show goes out on the serial
// port a row at a time, as each row ends, and the row being typed after
// each key (term_headless_flush). Kept out of terminal_putc, which is
// inlined into every command, so a build with a screen lays out the same.
PX_BSS static int headless_col;   // chars of the current row already sent
PX_COLD static void term_headless_flush(int newline) {
    while (headless_col > term_col) { headless_echo('\b'); headless_col--; }
    for (; headless_col < term_col; headless_col++) headless_echo(term_buf[term_row][headless_col]);
    if (newline) { headless_echo('\n'); headless_col = 0; }
}
PX_COLD void terminal_headless_flush(void) { term_headless_flush(0); }
PX_COLD static void term_headless_nl(void) { term_headless_flush(1); }

// Stage 68: term_newline (.pxl_text5, below) first hands the finished line
// to the desktop's copy of the console; the old body keeps its place here
PX_SIDE5 static void term_newline(void);
__attribute__((noinline)) static void term_newline_body(void) {
    if (__builtin_expect(px_headless, 0)) term_headless_nl();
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
    // UTF-8: one '?' per character the font lacks, so columns stay lined up
    if (((uint8_t)c & 0xC0) == 0x80) return;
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
spinlock_t inbox_lock __attribute__((aligned(64))) = SPINLOCK_INIT;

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

// The shell's working directory ("" is the root) and its paths
static char sh_cwd[FS_PATH_MAX];
int terminal_screen_last(void) { return term_row; }
const char *terminal_screen_row(int i) { return i>=0 && i<=term_row ? term_buf[i] : ""; }
const char *terminal_directory(void) { return sh_cwd[0] ? sh_cwd : "/"; }

// One argument: a word, or "a quoted one" (quotes taken off). Moves *a
// past it. Returns its length, -1 when there is none or it is too long.
static int arg_word(const char** a, char* out, int cap) {
    const char* p = *a;
    while (*p == ' ') p++;
    if (!*p) { *a = p; return -1; }
    int n = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') { if (n >= cap - 1) return -1; out[n++] = *p++; }
        if (*p == '"') p++;
    } else {
        while (*p && *p != ' ') { if (n >= cap - 1) return -1; out[n++] = *p++; }
    }
    out[n] = 0;
    *a = p;
    return n;
}

// The next argument made into an absolute path. 0 when there is none.
// The home folder the session is kept in ("" for root: anywhere; stage 53)
PX_BSS_LATE4 static char sh_home[FS_PATH_MAX];
int terminal_at_home(void) { return mystrcmp(sh_cwd,sh_home)==0; }
PX_COLD static int arg_path_at(const char** a, char* out);
PX_COLD static int c_su_at(const char* a);
PX_COLD static int c_cd_at(const char* a);

// Stage 53: in sched/users.c's session a path must be inside the user's home
__attribute__((noinline)) static int arg_path(const char** a, char* out) { return arg_path_at(a, out); }
PX_PAD(arg_path_pad, 101)

static int slen(const char* s) { int n = 0; while (s[n]) n++; return n; }

// --- Who is at the terminal: user and abilities -------------------------
// The terminal session starts as root (uid 0, every ability). `su N` acts
// as another user, `cap -x` gives an ability up; programs started from the
// terminal get the session's user and abilities. Only a session whose real
// user is root can go back with `su 0`.
static uint32_t sh_uid = 0, sh_caps = CAP_ALL;
static const uint32_t sh_real_uid = 0;

static const struct { char letter; const char* name; uint32_t cap; } cap_names[] = {
    { 'r', "read",  CAP_FS_READ }, { 'w', "write", CAP_FS_WRITE },
    { 's', "spawn", CAP_SPAWN },   { 'n', "net",   CAP_NET },
    { 'k', "kill",  CAP_KILL },    { 'a', "admin", CAP_ADMIN },
};
#define NCAPS 6

static void put_caps(uint32_t caps) {
    int any = 0;
    for (int i = 0; i < NCAPS; i++) {
        if (!(caps & cap_names[i].cap)) continue;
        if (any) terminal_putc(' ');
        terminal_puts(cap_names[i].name);
        any = 1;
    }
    if (!any) terminal_puts("none");
}

static int need(uint32_t cap) {
    if (sh_caps & cap) return 1;
    terminal_puts("Not allowed: needs ");
    put_caps(cap);
    terminal_puts(" (see id)\n");
    return 0;
}

static void put_ip(uint32_t ip) {
    char s[16];
    net_format_ip(ip, s);
    terminal_puts(s);
}

static void put2(uint32_t v) {
    terminal_putc((char)('0' + v / 10 % 10));
    terminal_putc((char)('0' + v % 10));
}

static int c_id(const char* a) {
    (void)a;
    terminal_puts("uid "); terminal_putnum(sh_uid);
    terminal_puts(sh_uid == 0 ? " (root)" : " (user)");
    terminal_puts("  can: "); put_caps(sh_caps); terminal_putc('\n');
    write_serial("[Term] id uid "); write_serial_hex(sh_uid);
    write_serial(" caps "); write_serial_hex(sh_caps); write_serial("\n");
    return 1;
}

__attribute__((noinline)) static int c_su(const char* a) { return c_su_at(a); }
PX_PAD(c_su_pad, 117)

PX_COLD static int c_su_at(const char* a) {
    if (users_any()) { terminal_puts(PX_STR("Accounts are on: an administrator uses admin.\n")); return 0; }
    if (*a < '0' || *a > '9') { terminal_puts("Usage: su UID\n"); return 0; }
    uint32_t uid = 0;
    while (*a >= '0' && *a <= '9') uid = uid * 10 + (uint32_t)(*a++ - '0');
    if (uid == 0) {
        if (sh_real_uid != 0) { terminal_puts("Not allowed.\n"); return 0; }
        sh_uid = 0;
        sh_caps = CAP_ALL;
    } else {
        sh_uid = uid;
        sh_caps &= CAP_USER;          // a user never has kill or admin
    }
    return c_id("");
}

// cap -nw: give up net and write. cap: show.
static int c_cap(const char* a) {
    if (*a == '-') {
        for (a++; *a && *a != ' '; a++) {
            int found = 0;
            for (int i = 0; i < NCAPS; i++)
                if (cap_names[i].letter == *a) { sh_caps &= ~cap_names[i].cap; found = 1; }
            if (!found) { terminal_puts("Letters: r w s n k a\n"); return 0; }
        }
    } else if (*a) {
        terminal_puts("Usage: cap -LETTERS (r w s n k a)\n");
        return 0;
    }
    return c_id("");
}

static int fs_report(int rc, const char* done) {
    switch (rc) {
    case FSE_OK: if (done) { terminal_puts(done); terminal_putc('\n'); } return 1;
    case FSE_PERM: terminal_puts("Not allowed: file is read-only or system (needs admin)\n"); return 0;
    case FSE_NOENT: terminal_puts("File not found.\n"); return 0;
    case FSE_SPACE: terminal_puts("Disk full.\n"); return 0;
    case FSE_NAME: terminal_puts("That name can't be used (none of \" * / : < > ? \\ | at the end . or space).\n"); return 0;
    case FSE_EXISTS: return 1;
    case FSE_ISDIR: terminal_puts("That is a directory.\n"); return 0;
    case FSE_NOTDIR: terminal_puts("Not a directory.\n"); return 0;
    case FSE_NOTEMPTY: terminal_puts("Directory not empty.\n"); return 0;
    case FSE_BUSY: terminal_puts("A program is saving a file; try again in a moment.\n"); return 0;
    default: terminal_puts("Disk error.\n"); return 0;
    }
}

// w NAME TEXT: replace the file with TEXT (\n is a new line)
static int write_cmd(const char* a, uint32_t flags) {
    if (!need(CAP_FS_WRITE)) return 0;
    char path[FS_PATH_MAX];
    if (!arg_path(&a, path)) { terminal_puts("Usage: w FILE TEXT\n"); return 0; }
    const char* text = a;
    while (*text == ' ') text++;
    static char body[TERM_INPUT_MAX + 2];
    int n = 0;
    for (const char* p = text; *p && n < TERM_INPUT_MAX; p++) {
        if (p[0] == '\\' && p[1] == 'n') { body[n++] = '\n'; p++; }
        else body[n++] = *p;
    }
    if (!(flags & FSW_APPEND) || n) body[n++] = '\n';
    if (sh_caps & CAP_ADMIN) flags |= FSW_ROOT;
    uint32_t len = (uint32_t)n;
    int rc = fat32_save(path, (const uint8_t*)body, len, flags);
    if (rc != FSE_OK) return fs_report(rc, NULL);
    terminal_puts(flags & FSW_APPEND ? "Added " : "Wrote ");
    terminal_putnum(len); terminal_puts(" B\n");
    return 1;
}
static int c_write(const char* a) { return write_cmd(a, 0); }
static int c_append(const char* a) { return write_cmd(a, FSW_APPEND); }

static int c_touch(const char* a) {
    if (!need(CAP_FS_WRITE)) return 0;
    char path[FS_PATH_MAX];
    if (!arg_path(&a, path)) { terminal_puts("Usage: touch FILE\n"); return 0; }
    uint32_t fl = FSW_EXCL | ((sh_caps & CAP_ADMIN) ? FSW_ROOT : 0);
    return fs_report(fat32_save(path, NULL, 0, fl), NULL);
}

static int c_rm(const char* a) {
    if (!need(CAP_FS_WRITE)) return 0;
    char path[FS_PATH_MAX];
    if (!arg_path(&a, path)) { terminal_puts("Usage: rm FILE\n"); return 0; }
    return fs_report(fat32_delete(path, (sh_caps & CAP_ADMIN) ? FSW_ROOT : 0), "Removed.");
}

static int c_mkdir(const char* a) {
    if (!need(CAP_FS_WRITE)) return 0;
    char path[FS_PATH_MAX];
    if (!arg_path(&a, path)) { terminal_puts("Usage: mkdir DIR\n"); return 0; }
    int rc = fat32_mkdir(path, 0);
    if (rc == FSE_EXISTS) { terminal_puts("Already there.\n"); return 0; }
    return fs_report(rc, NULL);
}

static int c_rmdir(const char* a) {
    if (!need(CAP_FS_WRITE)) return 0;
    char path[FS_PATH_MAX];
    if (!arg_path(&a, path)) { terminal_puts("Usage: rmdir DIR\n"); return 0; }
    return fs_report(fat32_rmdir(path, (sh_caps & CAP_ADMIN) ? FSW_ROOT : 0), NULL);
}

// mv FROM TO (TO an existing directory: into it, same name)
static int c_mv(const char* a) {
    if (!need(CAP_FS_WRITE)) return 0;
    char from[FS_PATH_MAX], to[FS_PATH_MAX];
    if (!arg_path(&a, from) || !arg_path(&a, to)) { terminal_puts("Usage: mv FROM TO\n"); return 0; }
    fat32_info_t in;
    if (fat32_lookup(to, &in, 0) == FSE_OK && (in.attr & 0x10)) {
        const char* leaf = from;
        for (const char* q = from; *q; q++) if (*q == '/') leaf = q + 1;
        char moved[FS_PATH_MAX];
        if (fs_path_join(to, leaf, moved, sizeof moved) < 0) { terminal_puts("Path too long.\n"); return 0; }
        memcpy(to, moved, sizeof moved);
    }
    return fs_report(fat32_rename(from, to, (sh_caps & CAP_ADMIN) ? FSW_ROOT : 0), NULL);
}

__attribute__((noinline)) static int c_cd(const char* a) { return c_cd_at(a); }
PX_PAD(c_cd_pad, 155)

PX_COLD static int c_cd_at(const char* a) {
    char path[FS_PATH_MAX];
    if (!arg_path(&a, path)) { memcpy(sh_cwd, sh_home, sizeof sh_cwd); return 1; }   // no word: home
    fat32_info_t in;
    int rc = fat32_lookup(path, &in, 0);
    if (rc != FSE_OK) return fs_report(rc, NULL);
    if (!(in.attr & 0x10)) return fs_report(FSE_NOTDIR, NULL);
    if (path[1] == 0) sh_cwd[0] = 0;
    else memcpy(sh_cwd, path, sizeof sh_cwd);
    return 1;
}

static int c_pwd(const char* a) {
    (void)a;
    terminal_puts(sh_cwd[0] ? sh_cwd : "/");
    terminal_putc('\n');
    return 1;
}

// at FILE +r -s +h: read-only, system, hidden (admin only)
// Filler after c_attr (kernel/layout.order): keeps the commands after it
// where stage 38 had them
PX_PAD(c_attr_pad, 31)    // 76 before stage 58 (cat says when a home file changed)
static int c_attr(const char* a) {
    if (!need(CAP_ADMIN)) return 0;
    char path[FS_PATH_MAX];
    int have = arg_path(&a, path);
    const char* f = a;
    while (*f == ' ') f++;
    if (!have || !*f) { terminal_puts("Usage: at FILE +r -r +s -s +h -h\n"); return 0; }
    uint8_t set = 0, clear = 0;
    while (*f) {
        if ((f[0] == '+' || f[0] == '-') && f[1]) {
            uint8_t bit = f[1] == 'r' ? FAT_ATTR_RO : f[1] == 's' ? FAT_ATTR_SYS :
                          f[1] == 'h' ? FAT_ATTR_HIDDEN : 0;
            if (!bit) { terminal_puts("Use r, s or h.\n"); return 0; }
            if (f[0] == '+') set |= bit; else clear |= bit;
            f += 2;
        } else f++;
    }
    return fs_report(fat32_set_attr(path, set, clear), "Done.");
}

// Order Hop counters: commits, held sectors written, cache flushes
PX_COLD static void df_order(void) {
    terminal_puts(PX_STR("Order: ")); terminal_putnum(fat32_commits);
    terminal_puts(PX_STR(" commits, ")); terminal_putnum(fat32_held_out);
    terminal_puts(PX_STR(" entry sectors, ")); terminal_putnum(ahci_flushes);
    terminal_puts(PX_STR(" cache flushes, ")); terminal_putnum(fat32_closes_quick);
    terminal_puts(PX_STR(" saves without waiting")); terminal_puts(fat32_commit_due ? PX_STR(", some waiting\n") : PX_STR("\n"));
}

PX_COLD static int c_sync(const char* a) {
    (void)a;
    if (fat32_sync()) terminal_puts(PX_STR("On the disk.\n"));
    else terminal_puts(PX_STR("Disk error while saving.\n"));
    return 1;
}

static int c_df(const char* a) {
    (void)a;
    uint64_t fr, total;
    fat32_space(&fr, &total);
    terminal_puts("Disk: "); terminal_putnum((total - fr) / 1024); terminal_puts(" / ");
    terminal_putnum(total / 1024); terminal_puts(" KB used, ");
    terminal_putnum(fr / 1024); terminal_puts(" KB free\n");
    terminal_puts("Written: "); terminal_putnum(fat32_files_written); terminal_puts(" files, ");
    terminal_putnum(fat32_bytes_written); terminal_puts(" B, ");
    terminal_putnum(ahci_writes); terminal_puts(" sectors\n");
    terminal_puts("FAT: "); terminal_putnum(fat32_fat_marks); terminal_puts(" entries changed, ");
    terminal_putnum(fat32_fat_sectors_out); terminal_puts(" sectors written\n");
    df_order();
    return 1;
}

// kb: what the kernel's own building blocks cost, in TSC cycles each
static inline uint64_t kb_tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) :: "memory");
    return ((uint64_t)hi << 32) | lo;
}
static void kb_line(const char* what, uint64_t cycles, uint64_t n) {
    uint64_t each = cycles / n;
    terminal_puts(what); terminal_puts(": "); terminal_putnum(each); terminal_puts(" cycles\n");
    write_serial("[KB] "); write_serial(what); write_serial(" "); write_serial_hex(each); write_serial("\n");
}
static int c_kb(const char* a) {
    (void)a;
    enum { N = 2000 };
    uint64_t fl = irq_save(), t;
    write_serial(lapic_x2 ? "[KB] mode x2apic\n" : "[KB] mode xapic\n");
    t = kb_tsc(); for (int i = 0; i < N; i++) (void)lapic_id();
    kb_line("APIC id read", kb_tsc() - t, N);
    t = kb_tsc(); for (int i = 0; i < N; i++) lapic_eoi();
    kb_line("APIC EOI", kb_tsc() - t, N);
    t = kb_tsc(); for (int i = 0; i < N; i++) smp_timer_oneshot(1000000000ULL);
    kb_line("timer arm", kb_tsc() - t, N);
    smp_timer_oneshot(1000);   // fire soon so the scheduler arms its own time again
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    t = kb_tsc(); for (int i = 0; i < N; i++) __asm__ volatile("mov %0, %%cr3" :: "r"(cr3) : "memory");
    kb_line("CR3 reload", kb_tsc() - t, N);
    irq_restore(fl);
    int other = -1;
    for (int i = 1; i < cpu_count; i++) if (cpus[i].online) { other = i; break; }
    if (other > 0) {
        t = kb_tsc(); for (int i = 0; i < 200; i++) lapic_send_ipi(cpus[other].lapic_id, LAPIC_RESCHED_VECTOR);
        kb_line("IPI send", kb_tsc() - t, 200);
    }
    // Disk: a command straight to the drive (no cache), 1 and 8 sectors
    void* pg = pmm_alloc_page();
    if (pg) {
        uint16_t* buf = (uint16_t*)((uint64_t)pg + HHDM_OFFSET);
        t = kb_tsc(); for (int i = 0; i < 50; i++) ahci_read(2048 + (uint64_t)i, 1, buf);
        kb_line("disk read 1 sector", kb_tsc() - t, 50);
        t = kb_tsc(); for (int i = 0; i < 50; i++) ahci_read(4096 + (uint64_t)i * 8, 8, buf);
        kb_line("disk read 8 sectors", kb_tsc() - t, 50);
        pmm_free_page(pg);
    }
    // File write: a 64 KB file through FAT32, then delete it again
    uint8_t* body = (uint8_t*)kmalloc(65536);
    if (body) {
        for (int i = 0; i < 65536; i++) body[i] = (uint8_t)i;
        uint64_t w0 = ahci_writes, c0 = ahci_cmds;
        t = kb_tsc();
        int rc = fat32_write_file("/KBTEST.BIN", body, 65536, FSW_ROOT);
        uint64_t took = kb_tsc() - t;
        uint64_t w1 = ahci_writes, c1 = ahci_cmds;
        // Read it back the way the file cache does: into 16 pages
        uint64_t ph[16];
        int got = 0;
        for (; got < 16; got++) { void* p = pmm_alloc_page(); if (!p) break; ph[got] = (uint64_t)p; }
        uint32_t cl = 0, sz = 0;
        uint64_t rtook = 0, c2 = c1, c3 = c1;
        int same = 0;
        if (got == 16 && fat32_find_file("/KBTEST.BIN", &cl, &sz)) {
            c2 = ahci_cmds;
            t = kb_tsc();
            if (fat32_read_pages(cl, sz, ph)) rtook = kb_tsc() - t;
            c3 = ahci_cmds;
            same = 1;
            for (int i = 0; i < 65536 && same; i++)
                if (((uint8_t*)(ph[i / 4096] + HHDM_OFFSET))[i % 4096] != (uint8_t)i) same = 0;
        }
        for (int i = 0; i < got; i++) pmm_free_page((void*)ph[i]);
        uint64_t w2 = ahci_writes;
        fat32_delete("/KBTEST.BIN", FSW_ROOT);
        uint64_t w3 = ahci_writes;
        kfree(body);
        if (rc == FSE_OK) {
            kb_line("write 64 KB file", took, 1);
            kb_line("  sectors written", w1 - w0, 1);
            kb_line("  disk commands", c1 - c0, 1);
            kb_line("read it back (64 KB)", rtook, 1);
            kb_line("  disk commands", c3 - c2, 1);
            terminal_puts(same ? "  bytes match: yes\n" : "  bytes match: NO\n");
            write_serial(same ? "[KB] read back matches\n" : "[KB] read back DIFFERS\n");
            kb_line("  sectors to delete it", w3 - w2, 1);
        }
    }
    return 1;
}

static int c_date(const char* a) {
    (void)a;
    rtc_time_t t;
    rtc_read(&t);
    terminal_putnum(t.year); terminal_putc('-'); put2(t.month); terminal_putc('-'); put2(t.day);
    terminal_putc(' ');
    put2(t.hour); terminal_putc(':'); put2(t.min); terminal_putc(':'); put2(t.sec);
    terminal_puts(" UTC\n");
    return 1;
}

static void put_hex(uint32_t v, int digits) {
    for (int i = digits - 1; i >= 0; i--) terminal_putc("0123456789abcdef"[(v >> (4 * i)) & 0xF]);
}

static int lspci_cb(const struct pci_device* d, void* ctx) {
    (void)ctx;
    terminal_putc(' ');
    put_hex(d->bus, 2); terminal_putc(':'); put_hex(d->slot, 2); terminal_putc('.');
    put_hex(d->func, 1); terminal_putc(' ');
    put_hex(d->vendor, 4); terminal_putc(':'); put_hex(d->device, 4); terminal_putc(' ');
    terminal_puts(pci_class_name(d->class_code, d->subclass));
    if (d->vendor == 0x8086 && d->device == 0x100E) terminal_puts(" (e1000, in use)");
    if (d->class_code == 1 && d->subclass == 6) terminal_puts(" (in use)");
    terminal_putc('\n');
    return 0;
}

static int c_lspci(const char* a) { (void)a; pci_for_each(lspci_cb, NULL); return 1; }

static int c_net(const char* a) {
    (void)a;
    if (!e1000_ready) { terminal_puts("No network card.\n"); return 0; }
    net_info_t ni;
    net_get_info(&ni);
    terminal_puts("IP "); put_ip(ni.ip);
    terminal_puts(ni.dhcp_done ? " (DHCP)" : " (fixed)");
    terminal_puts("  gw "); put_ip(ni.gw);
    terminal_puts("  dns "); put_ip(ni.dns); terminal_putc('\n');
    terminal_puts("MAC ");
    for (int i = 0; i < 6; i++) {
        put_hex(e1000_mac[i], 2);
        if (i < 5) terminal_putc(':');
    }
    terminal_puts(e1000_link_up() ? "  link up\n" : "  link down\n");
    terminal_puts("Frames in "); terminal_putnum(e1000_rx_count);
    terminal_puts(", out "); terminal_putnum(e1000_tx_count);
    uint64_t missed = e1000_missed_frames();
    terminal_puts(", dropped "); terminal_putnum(e1000_rx_drop);
    terminal_puts(", missed (ring full) "); terminal_putnum(missed); terminal_putc('\n');
    terminal_puts("Interrupts "); terminal_putnum(e1000_irqs);
    terminal_puts(", sleeps "); terminal_putnum(net_sleeps);
    terminal_puts(", wakeups "); terminal_putnum(net_wakeups); terminal_putc('\n');
    write_serial("[NETIRQ] irqs "); write_serial_hex(e1000_irqs);
    write_serial(" sleeps "); write_serial_hex(net_sleeps);
    write_serial(" wakeups "); write_serial_hex(net_wakeups); write_serial("\n");
    { extern uint64_t tcp_seg_in, tcp_seg_out, tcp_retrans, tcp_dropped_ooo;
      terminal_puts("TCP segments in "); terminal_putnum(tcp_seg_in);
      terminal_puts(", out "); terminal_putnum(tcp_seg_out);
      terminal_puts(", resent "); terminal_putnum(tcp_retrans);
      terminal_puts(", past a hole "); terminal_putnum(tcp_dropped_ooo); terminal_putc('\n');
      { extern uint64_t tcp_sack_rtx, tcp_fast_rtx, tcp_timeouts;
        terminal_puts("TCP fast resends "); terminal_putnum(tcp_fast_rtx);
        terminal_puts(", holes from SACK "); terminal_putnum(tcp_sack_rtx);
        terminal_puts(", timeouts "); terminal_putnum(tcp_timeouts); terminal_putc('\n'); }
      write_serial("[TCPSTAT] in "); write_serial_hex(tcp_seg_in);
      write_serial(" out "); write_serial_hex(tcp_seg_out);
      write_serial(" resent "); write_serial_hex(tcp_retrans);
      write_serial(" ooo "); write_serial_hex(tcp_dropped_ooo);
      write_serial(" rx "); write_serial_hex(e1000_rx_count);
      write_serial(" rxdrop "); write_serial_hex(e1000_rx_drop);
      write_serial(" missed "); write_serial_hex(missed);
      { extern uint64_t tcp_sack_rtx, tcp_fast_rtx, tcp_timeouts;
        write_serial(" fast "); write_serial_hex(tcp_fast_rtx);
        write_serial(" sack "); write_serial_hex(tcp_sack_rtx);
        write_serial(" timeouts "); write_serial_hex(tcp_timeouts); }
      write_serial("\n"); }
    return 1;
}

// tcp: open connections and counters; `tcp drop N` loses every Nth
// segment in each direction on purpose (0 stops), to watch retransmission work
static int c_tcp(const char* a) {
    while (*a == ' ') a++;
    if (a[0] == 'd' && a[1] == 'r') {
        if (!need(CAP_ADMIN)) return 0;
        while (*a && *a != ' ') a++;
        while (*a == ' ') a++;
        uint32_t n = 0;
        while (*a >= '0' && *a <= '9') n = n * 10 + (uint32_t)(*a++ - '0');
        tcp_drop_every = n;
        terminal_puts(n ? "Dropping every " : "Not dropping segments\n");
        if (n) { terminal_putnum(n); terminal_puts("th segment each way\n"); }
        return 1;
    }
    tcp_info_t ti[16];
    int n = tcp_list(ti, 16);
    if (!n) terminal_puts("No TCP connections.\n");
    for (int i = 0; i < n; i++) {
        terminal_putnum(ti[i].lport);
        terminal_puts(" -> ");
        put_ip(ti[i].rip);
        terminal_putc(':');
        terminal_putnum(ti[i].rport);
        terminal_putc(' ');
        terminal_puts(ti[i].state);
        terminal_puts("  rtt ");
        terminal_putnum(ti[i].srtt_us);
        terminal_puts(" us\n");
    }
    terminal_puts("Segments in "); terminal_putnum(tcp_seg_in);
    terminal_puts(", out "); terminal_putnum(tcp_seg_out);
    terminal_puts(", sent again "); terminal_putnum(tcp_retrans);
    terminal_puts(", out of order "); terminal_putnum(tcp_dropped_ooo); terminal_putc('\n');
    write_serial("[TCPSTAT] in "); write_serial_hex(tcp_seg_in);
    write_serial(" out "); write_serial_hex(tcp_seg_out);
    write_serial(" again "); write_serial_hex(tcp_retrans);
    write_serial(" ooo "); write_serial_hex(tcp_dropped_ooo); write_serial("\n");
    return 1;
}

// pi IP [N]: N echo requests (4 if not given), answered as they come back
static int c_ping(const char* a) {
    if (!need(CAP_NET)) return 0;
    uint32_t ip;
    if (!net_parse_ip(a, &ip)) { terminal_puts("Usage: ping IP [COUNT]\n"); return 0; }
    while (*a && *a != ' ') a++;
    while (*a == ' ') a++;
    int n = 0;
    while (*a >= '0' && *a <= '9') n = n * 10 + (*a++ - '0');
    if (n <= 0) n = 4;
    if (n > 100) n = 100;
    if (!net_ping_async(ip, n)) { terminal_puts("A ping is already running.\n"); return 0; }
    terminal_puts("Ping "); put_ip(ip); terminal_puts(" x"); terminal_putnum((uint64_t)n);
    terminal_putc('\n');
    return 1;
}

// ud IP PORT TEXT: send TEXT, show the answer if one comes within a second
static int c_udp(const char* a) {
    if (!need(CAP_NET)) return 0;
    uint32_t ip;
    if (!net_parse_ip(a, &ip)) { terminal_puts("Usage: udp IP PORT TEXT\n"); return 0; }
    while (*a && *a != ' ') a++;
    while (*a == ' ') a++;
    uint32_t port = 0;
    while (*a >= '0' && *a <= '9') port = port * 10 + (uint32_t)(*a++ - '0');
    while (*a == ' ') a++;
    if (!port || port > 65535) { terminal_puts("Usage: udp IP PORT TEXT\n"); return 0; }
    uint16_t me = (uint16_t)(40000 + (sched_now_ms() & 0x3FF));
    if (!net_udp_send(ip, (uint16_t)port, me, a, (uint32_t)slen(a))) {
        terminal_puts("Send failed.\n");
        return 0;
    }
    static char back[257];
    long n = net_udp_recv(me, back, 256, 1000, NULL, NULL, 0);
    if (n < 0) { terminal_puts("Sent, no answer within 1 s.\n"); return 1; }
    back[n] = 0;
    terminal_puts("Answer: "); terminal_puts(back);
    if (n && back[n - 1] != '\n') terminal_putc('\n');
    return 1;
}

PX_PAD(c_off_pad, 144)
PX_SIDE static int c_off(const char* a) {
    (void)a;
    if (!need(CAP_ADMIN)) return 0;
    write_serial("[Term] power off\n");
    fat32_sync();
    acpi_poweroff();
    terminal_puts("Power off did not work.\n");
    return 0;
}

PX_PAD(c_reboot_pad, 57)
PX_SIDE static int c_reboot(const char* a) {
    (void)a;
    if (!need(CAP_ADMIN)) return 0;
    write_serial("[Term] reboot\n");
    fat32_sync();
    acpi_reboot();
    return 0;
}

// --- Commands ---

static int ls_entry(const char* name, int n, const fat32_dirent_t* d, uint32_t slot, void* ctx) {
    (void)slot; (void)ctx;
    if (!name) { terminal_puts("  (changed while listing)\n"); return 0; }
    terminal_puts("  ");
    terminal_puts(name);
    // pad by characters, not bytes (a UTF-8 character starts with no 10xxxxxx)
    int w = 0;
    for (int i = 0; i < n; i++) if (((uint8_t)name[i] & 0xC0) != 0x80) w++;
    do terminal_putc(' '); while (++w < 16);
    if (d->attr & 0x10) {
        terminal_puts("<DIR>");
    } else {
        terminal_putnum(d->file_size);
        terminal_puts(" B");
        if (d->attr & (FAT_ATTR_RO | FAT_ATTR_SYS | FAT_ATTR_HIDDEN)) {
            terminal_puts("  ");
            if (d->attr & FAT_ATTR_RO) terminal_putc('r');
            if (d->attr & FAT_ATTR_SYS) terminal_putc('s');
            if (d->attr & FAT_ATTR_HIDDEN) terminal_putc('h');
        }
    }
    terminal_putc('\n');
    return 0;
}

static int cmd_ls(const char* a) {
    char path[FS_PATH_MAX];
    if (!arg_path(&a, path)) fs_path_join(sh_cwd, "", path, sizeof path);
    fat32_info_t in;
    int rc = fat32_lookup(path, &in, 0);
    if (rc != FSE_OK) return fs_report(rc, NULL);
    if (!(in.attr & 0x10)) return fs_report(FSE_NOTDIR, NULL);
    rc = fat32_list_dir(in.cluster, 0, ls_entry, NULL, NULL);
    return rc == FSE_OK ? 1 : fs_report(rc, NULL);
}

static int cmd_cat(const char* arg) {
    char path[FS_PATH_MAX];
    if (!arg_path(&arg, path)) { terminal_puts("Usage: cat FILE\n"); return 0; }
    if (!need(CAP_FS_READ)) return 0;
    uint32_t cluster = 0, size = 0;
    uint8_t attr = 0;
    if (!fat32_stat(path, &cluster, &size, &attr)) { terminal_puts("File not found.\n"); return 0; }
    if ((attr & FAT_ATTR_SYS) && !need(CAP_ADMIN)) return 0;
    uint8_t* buf = (uint8_t*)kmalloc(size + 1);
    if (!buf) { terminal_puts("Out of memory.\n"); return 0; }
    uint32_t got = fcrypt_read_file(cluster, size, buf);
    if (__builtin_expect(got != size, 0)) {          // stage 58: a home file changed on the disk
        kfree(buf);
        terminal_puts(PX_STR("Can't read it: changed on the disk, or not readable now.\n"));
        return 0;
    }
    uint32_t show = got > 2048 ? 2048 : got;
    for (uint32_t i = 0; i < show; i++) terminal_putc((char)buf[i]);
    if (show < size) terminal_puts("\n... (truncated)");
    if (show == 0 || buf[show - 1] != '\n' || show < size) terminal_putc('\n');
    kfree(buf);
    return 1;
}

// It runs as whoever started it, with at most its entitlements, in its own
// folder (stage 44: app_finish)
PX_SIDE static void start_as_shell(process_t* proc) {
    proc->uid = sh_uid;
    proc->caps = sh_caps;
    app_finish(proc);
    handle_shell_give(proc);
    sched_add(proc);
}

PX_LATE4 static int cmd_run_late(const char* arg);
// Stage 66: the body moved to cmd_run_late (it takes a Windows command line)
static int cmd_run(const char* arg) {
    PX_FILL(495);
    return cmd_run_late(arg);
}

// cmd_run lost 24 bytes to start_as_shell (stage 44) and gained 19 for its
// device words (stage 49): the code after it stays put
PX_PAD(cmd_run_pad, 5)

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
    terminal_puts(" PID NAME     UID STATE CPU NEED  USE CORES\n");
    for (int i = 0; i < n; i++) {
        sched_info_t* t = &info[i];
        terminal_putpad((uint64_t)t->id, 4); terminal_putc(' ');
        int len = 0;
        while (t->name[len]) terminal_putc(t->name[len++]);
        while (len++ < 9) terminal_putc(' ');
        terminal_putpad(t->uid, 3); terminal_putc(' ');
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

static int kill_one(uint64_t pid) {
    uint32_t owner;
    if (sched_owner((int)pid, &owner) && owner != sh_uid && !(sh_caps & CAP_KILL)) {
        terminal_puts("Not allowed: PID "); terminal_putnum(pid);
        terminal_puts(" belongs to uid "); terminal_putnum(owner); terminal_putc('\n');
        return 0;
    }
    if (sched_kill((int)pid)) {
        terminal_puts("Stopped PID "); terminal_putnum(pid); terminal_putc('\n');
        return 1;
    }
    terminal_puts("No such PID "); terminal_putnum(pid); terminal_putc('\n');
    return 0;
}

// kill PID, or kill * for every program
static int cmd_kill(const char* arg) {
    if (!arg || !*arg) { terminal_puts("Usage: kill PID\n"); return 0; }
    if (arg[0] == '*') {
        static sched_info_t info[16];
        int n = sched_snapshot(info, 16);
        int mine = 0, others = 0;
        for (int i = 0; i < n; i++) {
            if (info[i].uid == sh_uid || (sh_caps & CAP_KILL)) { kill_one((uint64_t)info[i].id); mine++; }
            else others++;
        }
        if (mine == 0) terminal_puts("Nothing of yours to stop.\n");
        if (others) { terminal_puts("Left "); terminal_putnum((uint64_t)others);
                      terminal_puts(" of other users running\n"); }
        return 1;
    }
    if (*arg < '0' || *arg > '9') { terminal_puts("Usage: kill PID\n"); return 0; }
    uint64_t pid = 0;
    while (*arg >= '0' && *arg <= '9') pid = pid * 10 + (uint64_t)(*arg++ - '0');
    return kill_one(pid);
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
#ifdef PX_NO_LOCKSTAT
    locks_out("Lock counting is off in this build (make LOCKSTAT=0).\n");
    n = 0;
#endif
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
    locks_num(held, 1); locks_out(" hits, ");
    fcache_stats2(&h, &m, &held);
    locks_num(h, 1); locks_out(" let go, ");
    locks_num(m, 1); locks_out(" kept on write, room ");
    locks_num(held, 1); locks_out(" pages\n");
    fat32_name_cache_stats(&h, &m);
    locks_out("name cache: ");
    locks_num(h, 1); locks_out(" hits, ");
    locks_num(m, 1); locks_out(" misses\n");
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
    extern uint64_t anon_huge_pages, anon_small_pages, anon_faults;
    locks_out("program memory: ");
    locks_num(anon_huge_pages, 1); locks_out(" 2MB pages, ");
    locks_num(anon_small_pages, 1); locks_out(" 4KB pages, filled by ");
    locks_num(anon_faults, 1); locks_out(" first touches\n");
    uint64_t fl = 0;
    for (int i = 0; i < cpu_count; i++) fl += cpus[i].tlb_flushes;
    locks_out("TLB flushes asked by other cores: ");
    locks_num(fl, 1); locks_out("\n");
    locks_out("ready programs lent to idle cores: ");
    locks_num(sched_lend_count(), 1); locks_out("\n");
    locks_out("disk interrupts: ");
    locks_num(ahci_irqs, 1); locks_out(", program waits slept: ");
    locks_num(ahci_sleeps, 1); locks_out("\n");
    locks_out("disk commands sent without waiting: ");
    locks_num(ahci_async, 1); locks_out(", waits for a write to the same sectors: ");
    locks_num(ahci_overlap_waits, 1); locks_out("\n");
    locks_out("file system lock waits slept: ");
    locks_num(fs_lock_sleeps, 1); locks_out(", shell gave up: ");
    locks_num(fs_lock_busy, 1); locks_out("\n");
}

// --- Shell: short commands that chain like a line of thought ---------------
//
//   r storm*3; p; k 4-6; m      run storm three times, list, stop 4..6, memory
//   r hello,storm && lk         run both; show the counters only if both started
//   !!   !r                     repeat the last line, or the last one starting "r"
//   al t=r storm*2;p            define t; then just type t
//
// A command is its full name, its short name, or any unique start of its name.

static int cmd_help(const char* arg);
static int cmd_alias(const char* arg);
static int cmd_history(const char* arg);


static int c_ps(const char* a) { (void)a; cmd_ps(); return 1; }
static int c_mem(const char* a) { (void)a; cmd_mem(); return 1; }
static int c_cpus(const char* a) { (void)a; cmd_cpus(); return 1; }
static int c_locks(const char* a) { cmd_locks(a); return 1; }
static int c_clear(const char* a) {
    (void)a;
    memset(term_buf, 0, sizeof(term_buf));
    term_row = 0;
    term_col = 0;
    return 1;
}
static int c_uptime(const char* a) {
    (void)a;
    uint64_t ms = sched_now_ms();
    terminal_puts("Uptime: "); terminal_putnum(ms / 1000); terminal_putc('.');
    terminal_putc((char)('0' + ms / 100 % 10)); terminal_putc((char)('0' + ms / 10 % 10));
    terminal_putc((char)('0' + ms % 10));
    terminal_puts(" s ("); terminal_putnum(timer_ticks); terminal_puts(" PIT ticks)\n");
    write_serial("[Term] uptime ms "); write_serial_hex(ms);
    write_serial(" ticks "); write_serial_hex(timer_ticks); write_serial("\n");
    return 1;
}
static int c_echo(const char* a) { terminal_puts(a); terminal_putc('\n'); return 1; }
static int c_serial(const char* a) {
    if (str_eq(a, "on")) syscall_serial_echo = 1;
    else if (str_eq(a, "off")) syscall_serial_echo = 0;
    terminal_puts("Program output to serial: ");
    terminal_puts(syscall_serial_echo ? "on\n" : "off\n");
    return 1;
}
static int c_ver(const char* a) { (void)a; terminal_puts("Proxima OS V2 (x86-64, UEFI)\n"); return 1; }

#define SH_EACH 1   // the argument is a list: a,b  3-5  3..5  each gets one call
#define SH_FILES 2  // a list of paths: split on spaces only, "quoted names" kept whole

typedef struct {
    const char* name;
    const char* abbr;
    const char* help;
    int (*fn)(const char* arg);
    int flags;
} sh_cmd_t;

static const sh_cmd_t sh_cmds[] = {
    { "help",    "?",  "this list",               cmd_help,    0 },
    { "ls",      "l",  "[DIR]  files on disk",    cmd_ls,      0 },
    { "cd",      "cd", "DIR  change directory",   c_cd,        0 },
    { "pwd",     "pw", "current directory",       c_pwd,       0 },
    { "mkdir",   "md", "DIR  make directories",   c_mkdir,     SH_EACH | SH_FILES },
    { "rmdir",   "rd", "DIR  remove empty ones",  c_rmdir,     SH_EACH | SH_FILES },
    { "mv",      "mv", "FROM TO  move or rename", c_mv,        0 },
    { "cat",     "c",  "FILE  print a file",      cmd_cat,     SH_EACH | SH_FILES },
    { "run",     "r",  "FILE  start a program",   cmd_run,     SH_EACH | SH_FILES },
    { "ps",      "p",  "programs and cores",      c_ps,        0 },
    { "kill",    "k",  "PID,*  stop programs",    cmd_kill,    SH_EACH },
    { "mem",     "m",  "memory use",              c_mem,       0 },
    { "cpus",    "cp", "cores, Hail Mary plan",   c_cpus,      0 },
    { "locks",   "lk", "lock and cache counters", c_locks,     0 },
    { "uptime",  "u",  "time since boot",         c_uptime,    0 },
    { "echo",    "e",  "TEXT  print text",        c_echo,      0 },
    { "serial",  "se", "on/off  copy to serial", c_serial,   0 },
    { "ver",     "v",  "version",                 c_ver,       0 },
    { "clear",   "cl", "clear the screen",        c_clear,     0 },
    { "alias",   "al", "N=LINE  name a line",     cmd_alias,   0 },
    { "history", "h",  "recent lines",            cmd_history, 0 },
    { "write",   "w",  "FILE TEXT  replace file", c_write,     0 },
    { "append",  "a",  "FILE TEXT  add to file",  c_append,    0 },
    { "touch",   "t",  "FILE  make empty file",   c_touch,     SH_EACH | SH_FILES },
    { "rm",      "x",  "FILE  delete files",      c_rm,        SH_EACH | SH_FILES },
    { "attr",    "at", "FILE +r-r+s-s+h-h",      c_attr,      0 },
    { "df",      "df", "disk space",              c_df,        0 },
    { "sync",    "sy", "save waiting changes",    c_sync,      0 },
    { "kbench",  "kb", "kernel step costs",       c_kb,        0 },
    { "id",      "i",  "user and abilities",      c_id,        0 },
    { "su",      "su", "UID  act as a user",      c_su,        0 },
    { "cap",     "ca", "-rwsnka  give up",        c_cap,       0 },
    { "date",    "d",  "clock (RTC)",             c_date,      0 },
    { "lspci",   "pc", "PCI devices",             c_lspci,     0 },
    { "net",     "n",  "network setup",           c_net,       0 },
    { "ping",    "pi", "IP [N]  echo requests",   c_ping,      0 },
    { "udp",     "ud", "IP PORT TEXT  send",      c_udp,       0 },
    { "tcp",     "tc", "connections [drop N]",    c_tcp,       0 },
    { "off",     "of", "power off",               c_off,       0 },
    { "reboot",  "rb", "restart",                 c_reboot,    0 },
};
#define SH_NCMDS ((int)(sizeof(sh_cmds) / sizeof(sh_cmds[0])))

// `?` lists every command three to a line; `? NAME` explains one
PX_PAD(cmd_help_pad, 613)
PX_SIDE static int cmd_help(const char* arg) {
    while (*arg == ' ') arg++;
    if (*arg) {
        for (int i = 0; i < SH_NCMDS; i++) {
            if (!str_eq(arg, sh_cmds[i].name) && !str_eq(arg, sh_cmds[i].abbr)) continue;
            terminal_puts(sh_cmds[i].abbr); terminal_putc(' ');
            terminal_puts(sh_cmds[i].name); terminal_puts(": ");
            terminal_puts(sh_cmds[i].help); terminal_putc('\n');
            return 1;
        }
        terminal_puts("No such command.\n");
        return 0;
    }
    terminal_puts("a;b  a&&b  cmd*3  k 3-5,7  !!  !r  ? NAME\n");
    for (int i = 0; i < SH_NCMDS; i++) {
        int n = 0;
        terminal_puts(sh_cmds[i].abbr);
        for (const char* p = sh_cmds[i].abbr; *p; p++) n++;
        while (n++ < 3) terminal_putc(' ');
        terminal_puts(sh_cmds[i].name);
        n = 0;
        for (const char* p = sh_cmds[i].name; *p; p++) n++;
        if (i % 3 == 2 || i == SH_NCMDS - 1) terminal_putc('\n');
        else while (n++ < 14) terminal_putc(' ');
    }
    return 1;
}

static int starts_with(const char* s, const char* pre) {
    while (*pre) if (*s++ != *pre++) return 0;
    return 1;
}

static int str_len(const char* s) { int n = 0; while (s[n]) n++; return n; }

static void str_copy(char* dst, const char* src, int max) {
    int i = 0;
    while (src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

// Full name or short name first, then the one command whose name starts so
static const sh_cmd_t* sh_find(const char* word, int quiet) {
    for (int i = 0; i < SH_NCMDS; i++)
        if (str_eq(word, sh_cmds[i].name) || str_eq(word, sh_cmds[i].abbr)) return &sh_cmds[i];
    const sh_cmd_t* hit = NULL;
    int hits = 0;
    for (int i = 0; i < SH_NCMDS; i++)
        if (starts_with(sh_cmds[i].name, word)) { hit = &sh_cmds[i]; hits++; }
    if (hits == 1) return hit;
    if (hits > 1 && !quiet) {
        terminal_puts("Which one? ");
        for (int i = 0; i < SH_NCMDS; i++)
            if (starts_with(sh_cmds[i].name, word)) { terminal_puts(sh_cmds[i].name); terminal_putc(' '); }
        terminal_putc('\n');
    }
    return NULL;
}

// --- Aliases and history ---
#define SH_ALIASES 16
#define SH_ALIAS_NAME 8
#define SH_HISTORY 16

static char sh_alias_name[SH_ALIASES][SH_ALIAS_NAME];
static char sh_alias_body[SH_ALIASES][TERM_INPUT_MAX + 1];
static char sh_hist[SH_HISTORY][TERM_INPUT_MAX + 1];
static int sh_hist_n = 0;   // lines ever kept; the newest is (n - 1) % SH_HISTORY

static int cmd_alias(const char* arg) {
    if (!arg || !*arg) {
        int any = 0;
        for (int i = 0; i < SH_ALIASES; i++) {
            if (!sh_alias_name[i][0]) continue;
            terminal_puts(" "); terminal_puts(sh_alias_name[i]); terminal_puts(" = ");
            terminal_puts(sh_alias_body[i]); terminal_putc('\n');
            any = 1;
        }
        if (!any) terminal_puts("No aliases. Example: al t=r storm*2;p\n");
        return 1;
    }
    if (arg[0] == '-') {
        for (int i = 0; i < SH_ALIASES; i++)
            if (sh_alias_name[i][0] && str_eq(sh_alias_name[i], arg + 1)) { sh_alias_name[i][0] = 0; return 1; }
        terminal_puts("No such alias.\n");
        return 0;
    }
    char name[SH_ALIAS_NAME];
    int n = 0;
    while (arg[n] && arg[n] != '=' && arg[n] != ' ' && n < SH_ALIAS_NAME - 1) { name[n] = arg[n]; n++; }
    name[n] = 0;
    const char* body = arg + n;
    while (*body == ' ') body++;
    if (*body != '=' || n == 0) { terminal_puts("Usage: al NAME=LINE\n"); return 0; }
    body++;
    while (*body == ' ') body++;
    int slot = -1;
    for (int i = 0; i < SH_ALIASES; i++) if (sh_alias_name[i][0] && str_eq(sh_alias_name[i], name)) slot = i;
    for (int i = 0; i < SH_ALIASES && slot < 0; i++) if (!sh_alias_name[i][0]) slot = i;
    if (slot < 0) { terminal_puts("Alias table full.\n"); return 0; }
    str_copy(sh_alias_name[slot], name, SH_ALIAS_NAME);
    str_copy(sh_alias_body[slot], body, TERM_INPUT_MAX + 1);
    return 1;
}

static const char* sh_alias_find(const char* word) {
    for (int i = 0; i < SH_ALIASES; i++)
        if (sh_alias_name[i][0] && str_eq(sh_alias_name[i], word)) return sh_alias_body[i];
    return NULL;
}

static int cmd_history(const char* arg) {
    (void)arg;
    int first = sh_hist_n > SH_HISTORY ? sh_hist_n - SH_HISTORY : 0;
    for (int i = first; i < sh_hist_n; i++) {
        terminal_putpad((uint64_t)(i + 1), 3); terminal_puts("  ");
        terminal_puts(sh_hist[i % SH_HISTORY]); terminal_putc('\n');
    }
    return 1;
}

static void sh_remember(const char* line) {
    if (!line[0]) return;
    if (sh_hist_n && str_eq(sh_hist[(sh_hist_n - 1) % SH_HISTORY], line)) return;
    str_copy(sh_hist[sh_hist_n % SH_HISTORY], line, TERM_INPUT_MAX + 1);
    sh_hist_n++;
}

// "!!" -> last line, "!r" -> last line starting with "r". NULL if none.
static const char* sh_recall(const char* bang) {
    int first = sh_hist_n > SH_HISTORY ? sh_hist_n - SH_HISTORY : 0;
    for (int i = sh_hist_n - 1; i >= first; i--) {
        const char* h = sh_hist[i % SH_HISTORY];
        if (bang[1] == '!' || starts_with(h, bang + 1)) return h;
    }
    return NULL;
}

// --- Running one line ---
static int sh_line(char* line, int depth);

// One item of a list argument: "7", or a range "3-5" / "3..5" run item by item
static int sh_each_item(const sh_cmd_t* c, char* item) {
    char* dash = item;
    while (*dash && *dash != '-' && *dash != '.') dash++;
    if (*dash && dash != item && item[0] >= '0' && item[0] <= '9') {
        char* hi = dash + 1;
        if (*dash == '.' && *hi == '.') hi++;
        if (*hi >= '0' && *hi <= '9') {
            uint64_t a = 0, b = 0;
            for (char* p = item; p < dash; p++) a = a * 10 + (uint64_t)(*p - '0');
            for (char* p = hi; *p >= '0' && *p <= '9'; p++) b = b * 10 + (uint64_t)(*p - '0');
            if (b < a || b - a > 64) { terminal_puts("Range too big.\n"); return 0; }
            int ok = 1;
            for (uint64_t v = a; v <= b; v++) {
                char num[24];
                int n = 0, k = 0;
                char tmp[24];
                uint64_t x = v;
                if (x == 0) tmp[k++] = '0';
                while (x) { tmp[k++] = (char)('0' + x % 10); x /= 10; }
                while (k) num[n++] = tmp[--k];
                num[n] = 0;
                ok &= c->fn(num);
            }
            return ok;
        }
    }
    return c->fn(item);
}

// One command, with its argument and an optional *N repeat at the end
static int sh_simple(char* cmd, int depth) {
    while (*cmd == ' ') cmd++;
    int len = str_len(cmd);
    while (len > 0 && cmd[len - 1] == ' ') cmd[--len] = 0;
    if (!len) return 1;

    // trailing *N: repeat the whole command N times
    int repeat = 1;
    {
        int i = len - 1;
        while (i > 0 && cmd[i] >= '0' && cmd[i] <= '9') i--;
        if (i > 0 && i < len - 1 && cmd[i] == '*') {
            repeat = 0;
            for (int k = i + 1; k < len; k++) repeat = repeat * 10 + (cmd[k] - '0');
            cmd[i] = 0;
            if (repeat < 1) repeat = 1;
            if (repeat > 64) { terminal_puts("At most *64.\n"); return 0; }
        }
    }

    char* arg = cmd;
    while (*arg && *arg != ' ') arg++;
    if (*arg) { *arg++ = 0; while (*arg == ' ') arg++; }

    const char* body = sh_alias_find(cmd);
    if (body) {
        if (depth >= 4) { terminal_puts("Aliases nest too deep.\n"); return 0; }
        int ok = 1;
        for (int r = 0; r < repeat; r++) {
            char buf[TERM_INPUT_MAX * 2 + 2];
            str_copy(buf, body, sizeof buf);
            if (*arg) {
                int n = str_len(buf);
                if (n < (int)sizeof buf - 2) { buf[n++] = ' '; buf[n] = 0; }
                str_copy(buf + n, arg, (int)sizeof buf - n);
            }
            ok &= sh_line(buf, depth + 1);
        }
        return ok;
    }

    const sh_cmd_t* c = sh_find(cmd, 0);
    if (!c) {
        if (!sh_find(cmd, 1)) {
            // sh_find printed choices for an ambiguous start; otherwise say so
            int ambiguous = 0;
            for (int i = 0; i < SH_NCMDS; i++) if (starts_with(sh_cmds[i].name, cmd)) ambiguous = 1;
            if (!ambiguous) { terminal_puts("Unknown command: "); terminal_puts(cmd); terminal_puts("  (? for help)\n"); }
        }
        return 0;
    }

    int ok = 1;
    for (int r = 0; r < repeat; r++) {
        if (!(c->flags & SH_EACH) || !*arg) { ok &= c->fn(arg); continue; }
        if (c->flags & SH_FILES) {
            const char* q = arg;
            char w[FS_PATH_MAX + 2];
            for (;;) {
                while (*q == ' ') q++;
                if (!*q) break;
                // keep the quotes: the command takes them off
                const char* st = q;
                if (*q == '"') { q++; while (*q && *q != '"') q++; if (*q) q++; }
                else while (*q && *q != ' ') q++;
                int len = (int)(q - st);
                if (len > FS_PATH_MAX + 1) { terminal_puts("Path too long.\n"); ok = 0; continue; }
                memcpy(w, st, (size_t)len);
                w[len] = 0;
                ok &= c->fn(w);
            }
            continue;
        }
        // a,b,c  or  a b c
        char items[TERM_INPUT_MAX + 1];
        str_copy(items, arg, sizeof items);
        char* p = items;
        while (*p) {
            while (*p == ',' || *p == ' ') p++;
            if (!*p) break;
            char* item = p;
            while (*p && *p != ',' && *p != ' ') p++;
            if (*p) *p++ = 0;
            ok &= sh_each_item(c, item);
        }
    }
    return ok;
}

// A whole line: commands joined by ; (always go on) or && (go on if it worked)
static int sh_line(char* line, int depth) {
    int ok = 1, skip = 0;
    char* p = line;
    while (*p) {
        char* start = p;
        int join = 0;   // 1 = ';'  2 = '&&'
        while (*p) {
            if (*p == ';') { join = 1; break; }
            if (*p == '&' && p[1] == '&') { join = 2; break; }
            p++;
        }
        char saved = *p;
        *p = 0;
        if (!skip) ok = sh_simple(start, depth);
        else skip = 0;
        if (!saved) break;
        p += (join == 2) ? 2 : 1;
        if (join == 2 && !ok) skip = 1;
    }
    return ok;
}

static void terminal_execute(char* line) {
    while (*line == ' ') line++;
    if (!line[0]) return;
    char buf[TERM_INPUT_MAX + 1];
    if (line[0] == '!' && line[1]) {
        const char* h = sh_recall(line);
        if (!h) { terminal_puts("Nothing to repeat.\n"); return; }
        str_copy(buf, h, sizeof buf);
        terminal_puts("> "); terminal_puts(buf); terminal_putc('\n');
    } else {
        str_copy(buf, line, sizeof buf);
    }
    sh_remember(buf);
    char work[TERM_INPUT_MAX + 1];
    str_copy(work, buf, sizeof work);
    sh_line(work, 0);
}

// Tab: finish the command word when only one command starts that way
static void terminal_complete(void) {
    int i = 0;
    while (i < term_input_len && term_input[i] != ' ' && term_input[i] != ';') i++;
    if (i != term_input_len || i == 0) return;   // only the first word, at the end
    term_input[term_input_len] = 0;
    const sh_cmd_t* hit = NULL;
    int hits = 0;
    for (int k = 0; k < SH_NCMDS; k++)
        if (starts_with(sh_cmds[k].name, term_input)) { hit = &sh_cmds[k]; hits++; }
    if (hits != 1) return;
    for (const char* p = hit->name + term_input_len; *p && term_input_len < TERM_INPUT_MAX; p++) {
        term_input[term_input_len++] = *p;
        terminal_putc(*p);
    }
    if (term_input_len < TERM_INPUT_MAX) { term_input[term_input_len++] = ' '; terminal_putc(' '); }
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
    } else if (c == '\t') {
        terminal_complete();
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
    terminal_puts("Proxima OS V2 terminal. Type ? for commands.\n");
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

// --- Stage 53 (User Hop): who is at the console --------------------------------


PX_COLD static int home_refuses(const char* path) {
    if (!sh_home[0]) return 0;
    int i = 0;
    for (; sh_home[i]; i++) {
        char x = path[i], y = sh_home[i];
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) break;
    }
    if (!sh_home[i] && (path[i] == 0 || path[i] == '/')) return 0;
    terminal_puts(PX_STR("Not allowed: outside your home folder ("));
    terminal_puts(sh_home);
    terminal_puts(PX_STR(")\n"));
    return 1;
}

PX_COLD static int arg_path_at(const char** a, char* out) {
    char w[FS_PATH_MAX];
    if (arg_word(a, w, sizeof w) < 0) return 0;
    if (fs_path_join(sh_cwd, w, out, FS_PATH_MAX) < 0) { terminal_puts("Path too long.\n"); return 0; }
    return !home_refuses(out);
}

// A new session: its user, abilities and home; it starts at home, with no
// aliases or history of the last one (one user's alias must never run as
// the next, or as root)
PX_COLD void terminal_set_session(uint32_t uid, uint32_t caps, const char* home) {
    sh_uid = uid;
    sh_caps = caps;
    int n = 0;
    while (home[n] && n < FS_PATH_MAX - 1) { sh_home[n] = home[n]; n++; }
    sh_home[n] = 0;
    memcpy(sh_cwd, sh_home, (size_t)n + 1);
    memset(sh_alias_name, 0, sizeof sh_alias_name);
    memset(sh_alias_body, 0, sizeof sh_alias_body);
    memset(sh_hist, 0, sizeof sh_hist);
    sh_hist_n = 0;
}

// The line typed so far (users_key reads it at Enter)
PX_COLD const char* terminal_line(void) {
    term_input[term_input_len] = 0;
    return term_input;
}

// users_key took a whole line: the line ends, then a prompt unless a
// password prompt is up now
PX_COLD void terminal_line_taken(int prompt) {
    term_input_len = 0;
    if (prompt) terminal_prompt();
    graphics_compose();
}

// Stage 66 (Win Hop): run FILE, or run "PROGRAM.EXE ARGS..." for a Windows
// program: in quotes, the words after the program are its command line.
// (The literal strings are the ones cmd_run had, so they stay where they were.)
PX_LATE4 static int cmd_run_late(const char* arg) {
    if (*arg == '+') return handle_shell_word(arg);    // a device for the next program (stage 49)
    char w[FS_PATH_MAX];
    int n = arg_word(&arg, w, FS_PATH_MAX - 4);
    if (n < 0) { terminal_puts("Usage: run FILE.ELF\n"); return 0; }
    if (!need(CAP_SPAWN | CAP_FS_READ)) return 0;
    // "PROGRAM ARGS": the program is the first word
    const char* args = NULL;
    for (int i = 0; i < n; i++)
        if (w[i] == ' ') {
            w[i] = 0;
            args = w + i + 1;
            while (*args == ' ') args++;
            n = i;
            break;
        }
    // No extension: .elf. Not here and no '/': the root (where programs live)
    int dot = 0, slash = 0;
    for (int i = 0; i < n; i++) { if (w[i] == '.') dot = 1; if (w[i] == '/') { slash = 1; dot = 0; } }
    char argbuf[FS_PATH_MAX];
    if (args) { int k = 0; for (; args[k] && k < FS_PATH_MAX - 1; k++) argbuf[k] = args[k]; argbuf[k] = 0; args = argbuf; }
    if (!dot) memcpy(w + n, ".elf", 5);
    char path[FS_PATH_MAX];
    uint32_t cl, sz;
    if (fs_path_join(sh_cwd, w, path, sizeof path) < 0) { terminal_puts("Path too long.\n"); return 0; }
    if (!slash && sh_cwd[0] && !fat32_find_file(path, &cl, &sz)) fs_path_join(NULL, w, path, sizeof path);
    process_t* proc;
    if (pe_is_exe(path)) proc = spawn_pe_args(path, sh_cwd, args);
    else {
        if (args && *args) { terminal_puts(PX_STRL4("Only Windows programs (.exe) take arguments for now.\n")); return 0; }
        proc = spawn_elf_process(path, sh_cwd);
    }
    if (!proc) { terminal_puts("Failed to load program.\n"); return 0; }
    start_as_shell(proc);
    terminal_puts("Started PID ");
    terminal_putnum((uint64_t)proc->id);
    terminal_putc('\n');
    return 1;
}

// Stage 68: the line the console is writing now (the prompt and what is
// being typed), for the desktop's Terminal
PX_LATE5 int terminal_cur_line(char* out, int cap) {
    int n = 0;
    while (n < cap - 1 && n < TERM_COLS && term_buf[term_row][n]) { out[n] = term_buf[term_row][n]; n++; }
    out[n] = 0;
    return n;
}

// Stage 68: the lines on the console now, for the desktop's scrollback
PX_LATE5 void terminal_desk_seed(void) {
    for (int r = 0; r < term_row && r < TERM_ROWS; r++) desk_line(term_buf[r]);
}

PX_SIDE5 static void term_newline(void) {
    desk_line(term_buf[term_row]);
    term_newline_body();
}
