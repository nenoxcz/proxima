// Tiny system call wrappers for Proxima OS user programs
#ifndef PROXIMA_USER_H
#define PROXIMA_USER_H

static inline long px_syscall1(long n, long a) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a) : "rcx", "r11", "memory");
    return ret;
}

static inline long px_syscall3(long n, long a, long b, long c) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return ret;
}

static inline void px_write(const char* s) { px_syscall1(1, (long)s); }
static inline void px_exit(void) { px_syscall1(2, 0); for (;;) {} }
static inline void px_sleep(long ms) { px_syscall1(6, ms); }
static inline long px_getcpu(void) { return px_syscall1(7, 0); }
static inline long px_uptime_ms(void) { return px_syscall1(8, 0); }
// Uptime in ms straight from the shared time page, with no system call
static inline long px_uptime_fast(void) {
    const volatile unsigned long* t = (const volatile unsigned long*)0x800000UL;
    unsigned long mult = t[1];
    if (!mult) return px_uptime_ms();
    unsigned int lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    unsigned long d = (((unsigned long)hi << 32) | lo) - t[0];
    return (long)(((unsigned __int128)d * mult) >> 64);
}
static inline long px_getpid(void) { return px_syscall1(9, 0); }
static inline long px_open(const char* path) { return px_syscall1(3, (long)path); }
static inline long px_read(long fd, void* buf, long n) { return px_syscall3(4, fd, (long)buf, n); }
static inline long px_close(long fd) { return px_syscall1(5, fd); }
static inline void px_yield(void) { px_syscall1(10, 0); }
// Map an open file read-only into this program; returns its address or 0
static inline const unsigned char* px_map_file(long fd) { return (const unsigned char*)px_syscall1(11, fd); }
// Run up to 64 system calls in one trip; each entry gets its result in ret
typedef struct { unsigned long nr, a, b, c, ret; } px_batch_t;
static inline long px_batch(px_batch_t* e, long n) { return px_syscall3(12, (long)e, n, 0); }

// Append a number to buf at *pos
static inline void px_putnum(char* buf, int* pos, unsigned long v) {
    char tmp[24];
    int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v > 0) { tmp[i++] = (char)('0' + v % 10); v /= 10; }
    while (i > 0) buf[(*pos)++] = tmp[--i];
}

static inline void px_putstr(char* buf, int* pos, const char* s) {
    while (*s) buf[(*pos)++] = *s++;
}

#endif
