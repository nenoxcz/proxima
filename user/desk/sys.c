// sys.c - what the desktop asks of the kernel (abi/pxdesk.h): the screen,
// the keys and the pointer, the console's text, the system's numbers
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "desk.h"
#include "../proxima.h"

long h_keys, h_ptr, h_scr;
px_desk_info_t si;
char tl[TLINES][160];
int tl_n, tl_ver;
static uint64_t text_pos;

static inline long sc3(long n, long a, long b, long c) {
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return r;
}

long sys_desk(long op, void* arg) { return sc3(SYS_DESK, op, h_scr, (long)arg); }

// The handles the kernel gave at start: keys, pointer, screen
int sys_init(void) {
    h_keys = px_h_start(0);
    h_ptr = px_h_start(1);
    h_scr = px_h_start(2);
    if (h_keys <= 0 || h_ptr <= 0 || h_scr <= 0) return -1;
    if (sys_desk(DESK_OWN, NULL) < 0) return -2;
    // the first reads take the input focus
    char k;
    px_devio_t d = { PX_DIO_READ, 0, 0, 0, 0, 0, (unsigned long)&k, 1, 1 };
    px_h_devio(h_keys, &d);
    px_ptr_ev_t e;
    px_devio_t d2 = { PX_DIO_READ, 0, 0, 0, 0, 0, (unsigned long)&e, sizeof e, 1 };
    px_h_devio(h_ptr, &d2);
    px_desk_input_t input={.keyboard=h_keys,.pointer=h_ptr};
    if (sys_desk(DESK_INPUT,&input)<0) return -3;
    return 0;
}

void sys_present(rect_t r) {
    r = rect_and(r, R(0, 0, SW, SH));
    if (rect_empty(r)) return;
    px_desk_rect_t q = { (uint64_t)(uintptr_t)fb, SW, r.x, r.y, r.w, r.h };
    sys_desk(DESK_PRESENT, &q);
}

void sys_info(void) {
    sys_desk(DESK_INFO, &si);
    sys_desk(DESK_NET, &route_info);
}

int sys_procs(px_desk_proc_t* out, int max) {
    px_desk_text_t t = { (uint64_t)(uintptr_t)out, (uint32_t)(max * sizeof *out), 0, 0 };
    long n = sys_desk(DESK_PROCS, &t);
    return n < 0 ? 0 : (int)n;
}

void sys_type(const char* s, int n) {
    px_desk_text_t t = { (uint64_t)(uintptr_t)s, (uint32_t)n, 0, 0 };
    sys_desk(DESK_TYPE, &t);
}

int sys_wait(uint32_t ms) {
    px_desk_text_t t = { 0, 0, ms, text_pos };
    return (int)sys_desk(DESK_WAIT, &t);
}

// -9 (EBADF): F12 took the keys back
int sys_keys(char* out, int max) {
    px_devio_t d = { PX_DIO_READ, 0, 0, 0, 0, 0, (unsigned long)out, (unsigned)max, 1 };
    long n = px_h_devio(h_keys, &d);
    return n == PX_ETIMEDOUT ? 0 : (int)n;
}

int sys_ptr(px_ptr_ev_t* out, int max) {
    px_devio_t d = { PX_DIO_READ, 0, 0, 0, 0, 0, (unsigned long)out, (unsigned)(max * sizeof *out), 1 };
    long n = px_h_devio(h_ptr, &d);
    if (n == PX_ETIMEDOUT) return 0;
    return n < 0 ? (int)n : (int)(n / (long)sizeof *out);
}

// The console wraps at its 52 columns: a full row and the one after it were
// one line, so they are joined here and wrapped again at the window's width
#define CONSOLE_COLS 52
static int last_full;
static void add_line(const char* s, int n) {
    if (last_full && tl_n > 0) {
        size_t l = strlen(tl[tl_n - 1]);
        if (l + (size_t)n > 159) n = (int)(159 - l);
        memcpy(tl[tl_n - 1] + l, s, (size_t)n);
        tl[tl_n - 1][l + (size_t)n] = 0;
        last_full = n == CONSOLE_COLS;
        tl_ver++;
        return;
    }
    last_full = n == CONSOLE_COLS;
    if (tl_n == TLINES) { memmove(tl[0], tl[1], sizeof tl[0] * (TLINES - 1)); tl_n--; }
    if (n > 159) n = 159;
    memcpy(tl[tl_n], s, (size_t)n);
    tl[tl_n][n] = 0;
    tl_n++;
    tl_ver++;
}

void sys_text_pull(void) {
    static char part[256];
    static int pn;
    char buf[512];
    for (;;) {
        px_desk_text_t t = { (uint64_t)(uintptr_t)buf, sizeof buf, 0, text_pos };
        long n = sys_desk(DESK_TEXT, &t);
        if (n <= 0) break;
        text_pos = t.pos;
        for (long i = 0; i < n; i++) {
            if (buf[i] == '\n') { add_line(part, pn); pn = 0; }
            else if (pn < 255) part[pn++] = buf[i];
        }
    }
}

void sys_cur_line(char* out, int cap) {
    px_desk_text_t t = { (uint64_t)(uintptr_t)out, (uint32_t)cap, 0, 0 };
    if (sys_desk(DESK_LINE, &t) < 0) out[0] = 0;
}

uint64_t now_ms(void) { return (uint64_t)px_uptime_ms(); }

// The real-time clock is UTC; the offset is the one Settings keeps
void local_time(int* y, int* mo, int* d, int* wd, int* h, int* mi) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t t = ts.tv_sec + (time_t)P.tz * 60;
    struct tm tm;
    gmtime_r(&t, &tm);
    *y = tm.tm_year + 1900; *mo = tm.tm_mon; *d = tm.tm_mday; *wd = tm.tm_wday; *h = tm.tm_hour; *mi = tm.tm_min;
}
