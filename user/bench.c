// bench.c - measures what a trip into the kernel costs on Proxima OS.
// Reports the best batch average in TSC cycles and in nanoseconds, so the
// same program can be rerun before and after a kernel change.
#include "proxima.h"

static inline unsigned long rdtsc(void) {
    unsigned int lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return ((unsigned long)hi << 32) | lo;
}

static unsigned long tsc_per_ms = 1;

static void report(const char* what, unsigned long cycles) {
    char line[128];
    int n = 0;
    px_putstr(line, &n, "BENCH ");
    px_putstr(line, &n, what);
    px_putstr(line, &n, ": ");
    px_putnum(line, &n, cycles);
    px_putstr(line, &n, " cycles, ");
    px_putnum(line, &n, cycles * 1000000UL / tsc_per_ms);
    px_putstr(line, &n, " ns\n");
    line[n] = 0;
    px_write(line);
}

#define BATCHES 5

// Best of BATCHES batch averages, so a timer tick in one batch doesn't count
static unsigned long best_of(long nr, long a, int per_batch) {
    unsigned long best = ~0UL;
    for (int b = 0; b < BATCHES; b++) {
        unsigned long t0 = rdtsc();
        for (int i = 0; i < per_batch; i++) px_syscall1(nr, a);
        unsigned long avg = (rdtsc() - t0) / (unsigned long)per_batch;
        if (avg < best) best = avg;
    }
    return best;
}

void _start(void) {
    // Calibrate the TSC against the kernel clock (55 ms steps) over ~1.1 s
    long ms0 = px_uptime_ms();
    while (px_uptime_ms() == ms0) {}
    ms0 = px_uptime_ms();
    unsigned long t0 = rdtsc();
    while (px_uptime_ms() - ms0 < 1100) {}
    long ms1 = px_uptime_ms();
    tsc_per_ms = (rdtsc() - t0) / (unsigned long)(ms1 - ms0);
    if (tsc_per_ms == 0) tsc_per_ms = 1;

    char line[64];
    int n = 0;
    px_putstr(line, &n, "BENCH on core ");
    px_putnum(line, &n, (unsigned long)px_getcpu());
    px_putstr(line, &n, ", TSC per ms ");
    px_putnum(line, &n, tsc_per_ms);
    line[n++] = '\n';
    line[n] = 0;
    px_write(line);

    // rdtsc itself, so the numbers below can be read against it
    unsigned long best = ~0UL;
    for (int b = 0; b < BATCHES; b++) {
        unsigned long s = rdtsc();
        for (int i = 0; i < 20000; i++) __asm__ volatile("" ::: "memory");
        unsigned long avg = (rdtsc() - s) / 20000;
        if (avg < best) best = avg;
    }
    report("empty loop step", best);

    report("getpid round trip", best_of(9, 0, 20000));
    report("uptime round trip", best_of(8, 0, 20000));
    // Same clock read from the shared time page, no trip into the kernel
    {
        unsigned long fbest = ~0UL;
        volatile long sink = 0;
        for (int b = 0; b < BATCHES; b++) {
            unsigned long s = rdtsc();
            for (int i = 0; i < 20000; i++) sink += px_uptime_fast();
            unsigned long avg = (rdtsc() - s) / 20000;
            if (avg < fbest) fbest = avg;
        }
        report("uptime from shared page", fbest);
        long a = px_uptime_ms(), f = px_uptime_fast(), c = px_uptime_ms();
        px_write((f >= a && f <= c) ? "BENCH shared clock agrees with kernel: ok\n"
                                    : "BENCH shared clock agrees with kernel: FAILED\n");
    }
    report("bad syscall number", best_of(99, 0, 20000));

    report("write empty string", best_of(1, (long)"", 200));
    // 64 getpid calls: one trip each, one SYS_BATCH, one ring enter
    {
        static px_batch_t b[64];
        static px_ring_t ring __attribute__((aligned(4096)));
        unsigned long one = ~0UL, bat = ~0UL, rng = ~0UL;
        int ring_ok = px_ring_setup(&ring) == 0, all_ok = 1;
        for (int k = 0; k < 200; k++) {
            unsigned long t0 = rdtsc();
            for (int i = 0; i < 64; i++) px_getpid();
            unsigned long t1 = rdtsc();
            for (int i = 0; i < 64; i++) b[i].nr = 9;
            px_batch(b, 64);
            unsigned long t2 = rdtsc();
            if (t1 - t0 < one) one = t1 - t0;
            if (t2 - t1 < bat) bat = t2 - t1;
            if (ring_ok) {
                unsigned long t3 = rdtsc();
                for (int i = 0; i < 64; i++) px_ring_post(&ring, 9, 0, 0, 0);
                px_ring_enter();
                unsigned long t4 = rdtsc();
                if (t4 - t3 < rng) rng = t4 - t3;
                if (ring.tail != ring.head || (long)ring.slot[(ring.tail - 1) & (PX_RING_SLOTS - 1)].ret != px_getpid())
                    all_ok = 0;
            }
        }
        report("64 getpid, one trip each (per call)", one / 64);
        report("64 getpid in one batch (per call)", bat / 64);
        if (ring_ok) {
            report("64 getpid through the ring (per call)", rng / 64);
            // posted now, run for free when the program yields
            for (int i = 0; i < 8; i++) px_ring_post(&ring, 9, 0, 0, 0);
            px_yield();
            px_write(ring.tail == ring.head && all_ok ? "BENCH ring results ok\n"
                                                      : "BENCH ring results FAILED\n");
        } else {
            px_write("BENCH ring setup FAILED\n");
        }
    }

    // Reading a file in 512-byte pieces
    unsigned long rbest = ~0UL;
    long total = 0;
    char buf[512];
    for (int b = 0; b < 3; b++) {
        long fd = px_open("HELLO.ELF");
        if (fd < 0) { px_write("BENCH open failed\n"); break; }
        total = 0;
        unsigned long s = rdtsc();
        for (;;) {
            long got = px_read(fd, buf, sizeof buf);
            if (got <= 0) break;
            total += got;
        }
        unsigned long took = rdtsc() - s;
        px_close(fd);
        if (took < rbest) rbest = took;
    }
    if (total > 0) {
        n = 0;
        px_putstr(line, &n, "read ");
        px_putnum(line, &n, (unsigned long)total);
        px_putstr(line, &n, " bytes in 512B pieces");
        line[n] = 0;
        report(line, rbest);
    }

    // Rabbit Gate: pointers into the kernel or into nothing must be refused,
    // not followed (before the gate, these crashed or leaked kernel memory)
    int refused = 0;
    if (px_syscall1(1, 0x7000DEAD0000L) == -1) refused++;              // unmapped
    if (px_syscall1(1, (long)0xffffffff80100000UL) == -1) refused++;    // kernel code
    if (px_syscall1(3, (long)0xffff800000001000UL) == -1) refused++;    // kernel memory as a path
    long fd = px_open("HELLO.ELF");
    if (fd >= 0) {
        if (px_read(fd, (void*)0xffff800000100000UL, 64) == -1) refused++; // write into the kernel
        px_close(fd);
    }
    n = 0;
    px_putstr(line, &n, "BENCH bad pointers refused: ");
    px_putnum(line, &n, (unsigned long)refused);
    px_putstr(line, &n, " of 4\n");
    line[n] = 0;
    px_write(line);

    px_write("BENCH done\n");
    px_exit();
}
