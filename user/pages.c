// pages.c - the same memory work on 4 KB pages and on 2 MB pages.
// Takes 32 blocks of 2 MB minus a page (the kernel gives those 4 KB pages)
// and 32 blocks of exactly 2 MB (the kernel gives each one a 2 MB page),
// then for each set: time to get the memory, a first write to every 4 KB,
// and random 8-byte reads spread over all 64 MB, which is where the TLB
// runs out on 4 KB pages. Checks the memory came zeroed and kept its data.
#include "proxima.h"

#define BLOCKS 32
#define BIG    (2UL << 20)
#define READS  (1UL << 21)

static inline unsigned long rdtsc(void) {
    unsigned int lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return ((unsigned long)hi << 32) | lo;
}

static unsigned long tsc_per_ms = 1;

static void line3(const char* a, unsigned long v, const char* b) {
    char s[160];
    int n = 0;
    px_putstr(s, &n, a);
    px_putnum(s, &n, v);
    px_putstr(s, &n, b);
    s[n] = 0;
    px_write(s);
}

static void run(const char* kind, unsigned long blk) {
    unsigned char* base[BLOCKS];
    unsigned long t0 = rdtsc();
    for (int i = 0; i < BLOCKS; i++) {
        base[i] = (unsigned char*)px_mem_map(blk);
        if (!base[i]) { px_write("PAGES out of memory\n"); return; }
    }
    unsigned long t_map = rdtsc() - t0;

    // First touch: every page must read zero, then gets its own mark
    unsigned long bad = 0;
    t0 = rdtsc();
    for (int i = 0; i < BLOCKS; i++)
        for (unsigned long o = 0; o < blk; o += 4096) {
            unsigned long* w = (unsigned long*)(base[i] + o);
            bad += *w != 0;
            *w = ((unsigned long)i << 32) | o;
        }
    unsigned long t_touch = rdtsc() - t0;

    // Random reads over all blocks: one 64-byte line each, LCG order
    unsigned long lines = (blk - 4096) / 64;   // same span for both kinds
    unsigned long x = 12345, sum = 0;
    unsigned long best = ~0UL;
    for (int rep = 0; rep < 3; rep++) {
        t0 = rdtsc();
        for (unsigned long k = 0; k < READS; k++) {
            x = x * 6364136223846793005UL + 1442695040888963407UL;
            unsigned long r = x >> 24;
            unsigned char* p = base[r % BLOCKS] + ((r / BLOCKS) % lines) * 64;
            sum += *(volatile unsigned long*)p;
        }
        unsigned long t = rdtsc() - t0;
        if (t < best) best = t;
    }

    // The marks are still there
    for (int i = 0; i < BLOCKS; i++)
        for (unsigned long o = 0; o < blk; o += 4096)
            bad += *(unsigned long*)(base[i] + o) != (((unsigned long)i << 32) | o);

    char s[200];
    int n = 0;
    px_putstr(s, &n, "PAGES ");
    px_putstr(s, &n, kind);
    px_putstr(s, &n, ": get 64MB ");
    px_putnum(s, &n, t_map * 1000 / tsc_per_ms);
    px_putstr(s, &n, " us, first write ");
    px_putnum(s, &n, t_touch * 1000 / tsc_per_ms);
    px_putstr(s, &n, " us, random read ");
    px_putnum(s, &n, best * 1000000 / tsc_per_ms / READS);
    px_putstr(s, &n, " ns, wrong ");
    px_putnum(s, &n, bad);
    px_putstr(s, &n, (sum & 1) ? " .\n" : " \n");
    s[n] = 0;
    px_write(s);
}

void _start(void) {
    long m0 = px_uptime_fast();
    while (px_uptime_fast() == m0) {}
    unsigned long c0 = rdtsc();
    long m1 = px_uptime_fast();
    while (px_uptime_fast() < m1 + 50) {}
    tsc_per_ms = (rdtsc() - c0) / (unsigned long)(px_uptime_fast() - m1);
    line3("PAGES tsc per ms ", tsc_per_ms, "\n");
    run("4KB pages", BIG - 4096);
    run("2MB pages", BIG);
    run("4KB pages again", BIG - 4096);
    run("2MB pages again", BIG);
    px_write("PAGES done\n");
    px_exit();
}
