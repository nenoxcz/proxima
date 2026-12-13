// Linux twin of Proxima's bench.elf + storm.elf, run as /init in QEMU TCG.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sched.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/reboot.h>

static inline unsigned long rdtsc(void) {
    unsigned int lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return ((unsigned long)hi << 32) | lo;
}
static long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000; }
static unsigned long tpm = 1;
static void report(const char* w, unsigned long c) { printf("LBENCH %s: %lu cycles, %lu ns\n", w, c, c * 1000000UL / tpm); fflush(stdout); }
#define BATCHES 5
#define BEST(expr, per) ({ unsigned long best = ~0UL; for (int b = 0; b < BATCHES; b++) { unsigned long t0 = rdtsc(); for (int i = 0; i < (per); i++) { expr; } unsigned long a = (rdtsc() - t0) / (per); if (a < best) best = a; } best; })

static void meminfo(const char* tag) {
    FILE* f = fopen("/proc/meminfo", "r"); if (!f) return;
    char l[128]; long tot = 0, avail = 0, fr = 0;
    while (fgets(l, sizeof l, f)) {
        sscanf(l, "MemTotal: %ld", &tot); sscanf(l, "MemAvailable: %ld", &avail); sscanf(l, "MemFree: %ld", &fr);
    }
    fclose(f);
    printf("LMEM %s: total %ld KB, used (total-available) %ld KB, used (total-free) %ld KB\n", tag, tot, tot - avail, tot - fr);
}

static void storm(int id) {
    long start = (now_ms() / 2000 + 2) * 2000;
    while (now_ms() < start) usleep(5000);
    unsigned long count = 0; long t0 = now_ms();
    while (now_ms() - t0 < 2000) { for (int i = 0; i < 64; i++) sched_yield(); count += 64; }
    printf("LSTORM %d core %d: yields %lu/s\n", id, sched_getcpu(), count * 1000 / (now_ms() - t0));
    char buf[512]; count = 0; t0 = now_ms();
    while (now_ms() - t0 < 2000) { int fd = open("/HELLO.ELF", O_RDONLY); if (fd < 0) break; while (read(fd, buf, 512) > 0) count++; close(fd); }
    printf("LSTORM %d core %d: reads %lu/s\n", id, sched_getcpu(), count * 1000 / (now_ms() - t0));
    unsigned long sum = 0; count = 0; t0 = now_ms();
    while (now_ms() - t0 < 2000) {
        int fd = open("/HELLO.ELF", O_RDONLY); if (fd < 0) break;
        unsigned char* m = mmap(0, 6000, PROT_READ, MAP_PRIVATE, fd, 0); close(fd);
        if (m == MAP_FAILED) break;
        for (int i = 0; i < 5552; i += 64) sum += m[i];
        munmap(m, 6000); count++;
    }
    printf("LSTORM %d core %d: mapped files %lu/s%s\n", id, sched_getcpu(), count * 1000 / (now_ms() - t0), sum ? "" : " (empty?)");
    count = 0; t0 = now_ms();
    struct timespec ms1 = {0, 1000000};
    while (now_ms() - t0 < 2000) { nanosleep(&ms1, 0); count++; }
    printf("LSTORM %d core %d: 1ms sleeps %lu/s\n", id, sched_getcpu(), count * 1000 / (now_ms() - t0));
    fflush(stdout);
}

int main(void) {
    mkdir("/proc", 0755); mount("proc", "/proc", "proc", 0, 0);
    mkdir("/dev", 0755); mount("devtmpfs", "/dev", "devtmpfs", 0, 0);
    int c = open("/dev/console", O_RDWR); if (c >= 0) { dup2(c, 1); dup2(c, 2); }
    setvbuf(stdout, 0, _IOLBF, 0);
    printf("LREADY uptime %.3f s\n", (double)now_ms() / 1000);
    meminfo("at init");
    int storms = 2; char cl[256] = {0};
    int f = open("/proc/cmdline", O_RDONLY); if (f >= 0) { read(f, cl, 255); close(f); }
    char* s = strstr(cl, "storms="); if (s) storms = atoi(s + 7);

    // calibrate TSC
    long m0 = now_ms(); while (now_ms() == m0) {} m0 = now_ms(); unsigned long t0 = rdtsc();
    while (now_ms() - m0 < 1100) {} tpm = (rdtsc() - t0) / (now_ms() - m0);
    printf("LBENCH on core %d, TSC per ms %lu, cpus %ld\n", sched_getcpu(), tpm, sysconf(_SC_NPROCESSORS_ONLN));
    report("empty loop step", BEST(__asm__ volatile("" ::: "memory"), 20000));
    report("getpid round trip", BEST(syscall(SYS_getpid), 20000));
    struct timespec ts;
    report("clock_gettime syscall round trip", BEST(syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &ts), 20000));
    report("clock_gettime vDSO (no syscall)", BEST(clock_gettime(CLOCK_MONOTONIC, &ts), 20000));
    report("bad syscall number", BEST(syscall(999), 20000));
    report("write empty string", BEST(write(1, "", 0), 200));
    unsigned long rb = ~0UL; char buf[512]; long total = 0;
    for (int b = 0; b < 3; b++) { int fd = open("/HELLO.ELF", O_RDONLY); total = 0; unsigned long st = rdtsc();
        for (;;) { long g = read(fd, buf, 512); if (g <= 0) break; total += g; } unsigned long tk = rdtsc() - st; close(fd); if (tk < rb) rb = tk; }
    char what[64]; snprintf(what, sizeof what, "read %ld bytes in 512B pieces", total); report(what, rb);
    // spawn: fork+exec of a tiny program and wait for it
    unsigned long sb = ~0UL;
    for (int i = 0; i < 10; i++) { unsigned long st = rdtsc(); pid_t p = fork(); if (!p) { execl("/true", "true", (char*)0); _exit(1); } waitpid(p, 0, 0); unsigned long tk = rdtsc() - st; if (tk < sb) sb = tk; }
    report("fork+exec+exit+wait of a tiny static program", sb);

    printf("LSTORM starting %d copies\n", storms);
    for (int i = 0; i < storms; i++) if (!fork()) { storm(i + 1); _exit(0); }
    for (int i = 0; i < storms; i++) wait(0);
    meminfo("after storms");
    printf("LDONE\n"); fflush(stdout);
    sync(); reboot(RB_POWER_OFF);
    return 0;
}
