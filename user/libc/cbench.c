// C library speed: the costs a normal program pays, each timed alone.
// Every line prints the cost of one operation (or the speed), so runs can
// be compared before and after a change.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static volatile long sink;

// The whole set runs PASSES times; each line keeps its best pass (least
// time, most MB/s), since QEMU's timing can swing 2x between runs.
enum { PASSES = 5, MAX_LINES = 64 };
static struct { const char* what; double v; int mbs; } line[MAX_LINES];
static int lines, pass;

static void keep(const char* what, double v, int mbs) {
    for (int i = 0; i < lines; i++) {
        if (strcmp(line[i].what, what) != 0) continue;
        if (mbs ? v > line[i].v : v < line[i].v) line[i].v = v;
        return;
    }
    if (lines < MAX_LINES) { line[lines].what = what; line[lines].v = v; line[lines].mbs = mbs; lines++; }
}

static void per_op(const char* what, double ns, long n) { keep(what, ns / (double)n, 0); }
static void per_mb(const char* what, double mbs) { keep(what, mbs, 1); }


static inline long rawsc(long n, long a, long b, long c) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return ret;
}
static volatile int fword;

static volatile unsigned long raw_started;
static inline unsigned long tsc(void) { unsigned lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((unsigned long)hi << 32) | lo; }
static volatile long raw_cpu;
static char raw_stack[16384] __attribute__((aligned(16)));
static void raw_entry(long a) {
    (void)a;
    raw_cpu = rawsc(7, 0, 0, 0);
    raw_started = tsc();
    rawsc(31, 0, 0, 0);
    for (;;) {}
}

static void* empty_thread(void* a) { return a; }
static volatile double started_at;
static void* stamp_thread(void* a) { started_at = now_ns(); return a; }

static pthread_mutex_t pm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pc = PTHREAD_COND_INITIALIZER;
static int turn;
static const int ROUNDS = 2000;

static void* ponger(void* a) {
    (void)a;
    for (int i = 0; i < ROUNDS; i++) {
        pthread_mutex_lock(&pm);
        while (turn != 1) pthread_cond_wait(&pc, &pm);
        turn = 0;
        pthread_cond_signal(&pc);
        pthread_mutex_unlock(&pm);
    }
    return NULL;
}

static void run_all(void) {
    double t;
    long n;

    n = 100000; t = now_ns();
    for (long i = 0; i < n; i++) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); sink += ts.tv_nsec; }
    per_op("clock_gettime MONOTONIC", now_ns() - t, n);

    n = 100000; t = now_ns();
    for (long i = 0; i < n; i++) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); sink += ts.tv_nsec; }
    per_op("clock_gettime REALTIME", now_ns() - t, n);

    n = 100000; t = now_ns();
    for (long i = 0; i < n; i++) sink += getpid();
    per_op("getpid", now_ns() - t, n);

    n = 200000; t = now_ns();
    for (long i = 0; i < n; i++) { void* p = malloc(64); sink += (long)p; free(p); }
    per_op("malloc+free 64 B", now_ns() - t, n);

    {
        enum { K = 4096 };
        static void* ps[K];
        n = 50; t = now_ns();
        for (long r = 0; r < n; r++) {
            for (int i = 0; i < K; i++) ps[i] = malloc(16 + (i * 37) % 2000);
            for (int i = 0; i < K; i++) free(ps[(i * 1031) % K]);
        }
        per_op("malloc+free mixed 16-2 KB", now_ns() - t, n * K);
    }

    n = 2000; t = now_ns();
    for (long i = 0; i < n; i++) { char* p = malloc(256 * 1024); p[0] = 1; sink += p[0] + (long)p; free(p); }
    per_op("malloc+touch+free 256 KB", now_ns() - t, n);

    {
        size_t sz = 4 << 20;
        // The source starts 7 pages + 64 bytes into its block: two big
        // blocks start at the same offset within a 2 MB page, and then every
        // source page and destination page share a slot in QEMU's direct-
        // mapped TLB (a test artifact that cut memcpy to a tenth)
        char* a0 = malloc(sz + 65536); char* b = malloc(sz);
        char* a = a0 + 7 * 4096 + 64;
        memset(a, 1, sz); memset(b, 2, sz);
        n = 50; t = now_ns();
        for (long i = 0; i < n; i++) { memcpy(b, a, sz); sink += b[i]; }
        double s = (now_ns() - t) / 1e9;
        per_mb("memcpy 4 MB", (double)sz * n / s / 1e6);
        n = 50; t = now_ns();
        for (long i = 0; i < n; i++) { memset(a, (int)i, sz); sink += a[i]; }
        s = (now_ns() - t) / 1e9;
        per_mb("memset 4 MB", (double)sz * n / s / 1e6);
        n = 200000; t = now_ns();
        for (long i = 0; i < n; i++) { memcpy(b + (i & 1023), a + 64, 100); sink += b[i & 1023]; }
        per_op("memcpy 100 B", now_ns() - t, n);
        memset(a, 'x', 65536); a[65535] = 0;
        n = 200; t = now_ns();
        for (long i = 0; i < n; i++) sink += strlen(a + (i & 7));
        double s2 = (now_ns() - t) / 1e9;
        per_mb("strlen 64 KB", 65535.0 * n / s2 / 1e6);
        a[1000] = 'y';
        // (the barrier keeps the compiler from computing these once for the loop)
        n = 2000; t = now_ns();
        for (long i = 0; i < n; i++) { __asm__ volatile("" ::: "memory"); sink += (long)strchr(a + (i & 7), 'y'); }
        per_op("strchr 1 KB", now_ns() - t, n);
        n = 2000; t = now_ns();
        for (long i = 0; i < n; i++) { __asm__ volatile("" ::: "memory"); sink += memcmp(a + 2 + (i & 7), a + 1 + (i & 7), 4000); }
        per_op("memcmp 1 KB until a difference", now_ns() - t, n);
        n = 2000; t = now_ns();
        for (long i = 0; i < n; i++) { __asm__ volatile("" ::: "memory"); sink += (long)memchr(a + (i & 7), 'y', 4000); }
        per_op("memchr 1 KB", now_ns() - t, n);
        a[1000] = 'x';
        memcpy(b, a, 2000); b[1500] = 'z'; b[2000] = 0; a[2000] = 0;
        n = 2000; t = now_ns();
        for (long i = 0; i < n; i++) { __asm__ volatile("" ::: "memory"); sink += strcmp(a + (i & 7), b + (i & 7)); }
        per_op("strcmp 1.5 KB", now_ns() - t, n);
        free(a0); free(b);
    }

    {
        char buf[128];
        n = 100000; t = now_ns();
        for (long i = 0; i < n; i++) sink += snprintf(buf, sizeof buf, "%d %s %x", (int)i, "abc", (unsigned)i);
        per_op("snprintf int/str/hex", now_ns() - t, n);
    }

    n = 1000000; t = now_ns();
    for (long i = 0; i < n; i++) { pthread_mutex_lock(&pm); sink++; pthread_mutex_unlock(&pm); }
    per_op("mutex lock+unlock", now_ns() - t, n);

    n = 200; t = now_ns();
    for (long i = 0; i < n; i++) { pthread_t th; pthread_create(&th, NULL, empty_thread, NULL); pthread_join(th, NULL); }
    per_op("pthread create+join", now_ns() - t, n);

    {
        double c = 0, s = 0, j = 0;
        n = 100;
        for (long i = 0; i < n; i++) {
            pthread_t th;
            started_at = 0;
            double t0 = now_ns();
            int rc = pthread_create(&th, NULL, stamp_thread, NULL);
            double t1 = now_ns();
            if (rc) { printf("CBENCH pthread_create failed: %d at %ld\n", rc, i); break; }
            long spins = 0;
            while (!started_at) { if (++spins == 2000000000L) printf("CBENCH thread %ld not started\n", i); }
            double t2 = now_ns();
            pthread_join(th, NULL);
            double t3 = now_ns();
            c += t1 - t0; s += started_at - t0; j += t3 - t2;
        }
        per_op("  pthread_create call", c, n);
        per_op("  until the thread runs", s, n);
        per_op("  pthread_join (already done)", j, n);
    }



    {   // bare SYS_THREAD_CREATE, no C library in the way
        double c = 0, r = 0;
        long same = 0;
        double ns_per_tsc = 1e6 / (double)((volatile unsigned long*)0x7FFF00000000UL)[2];
        n = 100;
        for (long i = 0; i < n; i++) {
            raw_started = 0;
            long me = rawsc(7, 0, 0, 0);
            unsigned long t0 = tsc();
            long id = rawsc(30, (long)raw_entry, (long)(raw_stack + sizeof raw_stack - 64), 0);
            unsigned long t1 = tsc();
            if (id < 0) { printf("CBENCH raw create failed %ld\n", id); break; }
            while (!raw_started) {}
            if (raw_cpu == me) same++;
            c += (double)(t1 - t0) * ns_per_tsc; r += (double)(raw_started - t0) * ns_per_tsc;
            for (volatile int k = 0; k < 20000; k++) {}   // let it leave the stack
        }
        per_op("  sys thread_create", c, n);
        per_op("  sys thread until it runs", r, n);
        if (pass == 0) printf("CBENCH   same core as creator          %ld of %ld\n", same, n);
    }
    {   // the system calls pthread_create and join make, one by one
        double m = 0, g = 0, u = 0, w = 0;
        n = 200;
        for (long i = 0; i < n; i++) {
            double t0 = now_ns();
            long r = rawsc(36, 0, 0x101000, 1 | 4);
            double t1 = now_ns();
            rawsc(37, r, 4096, 0);
            double t2 = now_ns();
            rawsc(37, r + 4096, 0x100000, 0);
            double t3 = now_ns();
            rawsc(33, (long)&fword, 1, 0);
            double t4 = now_ns();
            m += t1 - t0; g += t2 - t1; u += t3 - t2; w += t4 - t3;
        }
        per_op("  sys vm_map 1MB small", m, n);
        per_op("  sys vm_unmap guard", g, n);
        per_op("  sys vm_unmap 1MB", u, n);
        per_op("  sys futex_wake nobody", w, n);
    }
    {
        pthread_t th;
        pthread_create(&th, NULL, ponger, NULL);
        t = now_ns();
        for (int i = 0; i < ROUNDS; i++) {
            pthread_mutex_lock(&pm);
            turn = 1;
            pthread_cond_signal(&pc);
            while (turn != 0) pthread_cond_wait(&pc, &pm);
            pthread_mutex_unlock(&pm);
        }
        per_op("cond ping-pong round trip", now_ns() - t, ROUNDS);
        pthread_join(th, NULL);
    }

    {
        FILE* f = fopen("KERNEL.ELF", "rb");
        if (f) {
            static char fb[64 * 1024];
            long total = 0;
            t = now_ns();
            for (int r = 0; r < 20; r++) {
                fseek(f, 0, SEEK_SET);
                size_t got;
                while ((got = fread(fb, 1, sizeof fb, f)) > 0) total += (long)got;
            }
            double s = (now_ns() - t) / 1e9;
            per_mb("fread file (cached)", (double)total / s / 1e6);
            t = now_ns();
            n = 20000; long c = 0;
            fseek(f, 0, SEEK_SET);
            for (long i = 0; i < n; i++) { int ch = fgetc(f); if (ch == EOF) { fseek(f, 0, SEEK_SET); } c += ch; }
            per_op("fgetc", now_ns() - t, n);
            sink += c;
            fclose(f);
        } else {
            if (pass == 0) printf("CBENCH fread: no KERNEL.ELF\n");
        }
    }
}

int main(void) {
    for (pass = 0; pass < PASSES; pass++) run_all();
    for (int i = 0; i < lines; i++) {
        if (line[i].mbs) printf("CBENCH %-28s %10.0f MB/s\n", line[i].what, line[i].v);
        else printf("CBENCH %-28s %10.1f ns\n", line[i].what, line[i].v);
    }
    printf("CBENCH done (best of %d)\n", PASSES);
    return 0;
}

