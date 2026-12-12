// Tiny system call wrappers for Proxima OS user programs
#ifndef PROXIMA_USER_H
#define PROXIMA_USER_H

static inline long px_syscall1(long n, long a) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a) : "rcx", "r11", "memory");
    return ret;
}

static inline void px_write(const char* s) { px_syscall1(1, (long)s); }
static inline void px_exit(void) { px_syscall1(2, 0); for (;;) {} }
static inline void px_sleep(long ms) { px_syscall1(6, ms); }
static inline long px_getcpu(void) { return px_syscall1(7, 0); }
static inline long px_uptime_ms(void) { return px_syscall1(8, 0); }
static inline long px_getpid(void) { return px_syscall1(9, 0); }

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
