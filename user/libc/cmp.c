// cmp.c - the same backend costs, measured the same way on Proxima and on
// Linux, so the two can be put side by side. Builds unchanged for both:
// with mlibc for Proxima, and as a static glibc program for Linux, where it
// is /init (it mounts the test disk, runs, and powers off).
//
// Every line keeps its best of PASSES passes (least time, most MB/s): QEMU's
// timing swings between runs.
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef CMP_LINUX
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#endif

enum { PASSES = 3, MAX_LINES = 40 };
static struct { const char* what; double v; int mbs; } line[MAX_LINES];
static int lines;

static double now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static void keep(const char* what, double v, int mbs) {
    for (int i = 0; i < lines; i++) {
        if (strcmp(line[i].what, what) != 0) continue;
        if (mbs ? v > line[i].v : v < line[i].v) line[i].v = v;
        return;
    }
    if (lines < MAX_LINES) { line[lines].what = what; line[lines].v = v; line[lines].mbs = mbs; lines++; }
}
static void per_op(const char* what, double ns, long n) { keep(what, ns / (double)n, 0); }
static void mb_s(const char* what, double bytes, double ns) { keep(what, bytes / (ns / 1e9) / 1e6, 1); }

static volatile long sink;
// keeps the compiler from dropping a malloc/free pair or a copy nobody reads
static void escape(void* p) { __asm__ volatile("" : : "g"(p) : "memory"); }

#ifdef CMP_LINUX
#define TESTFILE "/mnt/CMPTEST.BIN"
#define SMALLFILE "/mnt/CMPSMALL.BIN"
static long px_unlink(const char* p) { return unlink(p); }
static int to_disk(FILE* f) { (void)f; return 0; }   // saved later, from the page cache
static long my_getpid(void) { return syscall(SYS_getpid); }   // the real system call, never cached
#else
#define TESTFILE "CMPTEST.BIN"
#define SMALLFILE "CMPSMALL.BIN"
// mlibc has no unlink for Proxima yet, so call the kernel directly
static long px_unlink(const char* path) {
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(15L), "D"(path) : "rcx", "r11", "memory");
    return r;
}
static int to_disk(FILE* f) { (void)f; return 0; }   // close sends the file to the disk
static long my_getpid(void) { return getpid(); }
#endif

// ---- threads ----
static void* nothing(void* a) { return a; }

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static long shared_count;
#define CONTENDED_EACH 50000
static void* adder(void* a) {
    (void)a;
    for (int i = 0; i < CONTENDED_EACH; i++) {
        pthread_mutex_lock(&mtx);
        shared_count++;
        pthread_mutex_unlock(&mtx);
    }
    return NULL;
}

static pthread_mutex_t pm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pc = PTHREAD_COND_INITIALIZER;
static int turn;   // 0: main's turn, 1: the other's
#define PINGS 5000
static void* ponger(void* a) {
    (void)a;
    for (int i = 0; i < PINGS; i++) {
        pthread_mutex_lock(&pm);
        while (turn != 1) pthread_cond_wait(&pc, &pm);
        turn = 0;
        pthread_cond_signal(&pc);
        pthread_mutex_unlock(&pm);
    }
    return NULL;
}

static unsigned char* big;
#define BIG (16u << 20)
#define FILESZ (4u << 20)

static int write_file(const char* name, unsigned seed, unsigned size) {
    for (unsigned i = 0; i < size / 4; i++) ((unsigned*)big)[i] = i * 2654435761u + seed;
    FILE* f = fopen(name, "wb");
    if (!f) return 0;
    size_t n = fwrite(big, 1, size, f);
    int ok = to_disk(f) == 0;
    ok &= fclose(f) == 0 && n == size;
    return ok;
}

static int fails;

// The fsync items (stage 40) live after main, so that the code of every
// older item stays byte for byte as it was (under QEMU a loop that moves
// by a few bytes can time 5% apart)
static void sync_items(int pass);

static void one_pass(int pass) {
    double t;
    long n;

    n = 100000; t = now_ns();
    for (long i = 0; i < n; i++) sink += my_getpid();
    per_op("getpid (system call)", now_ns() - t, n);

    n = 100000; t = now_ns();
    for (long i = 0; i < n; i++) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); sink += ts.tv_nsec; }
    per_op("clock_gettime", now_ns() - t, n);

    n = 50000; t = now_ns();
    for (long i = 0; i < n; i++) sched_yield();
    per_op("sched_yield (alone)", now_ns() - t, n);

    n = 200; t = now_ns();
    for (long i = 0; i < n; i++) {
        pthread_t th;
        if (pthread_create(&th, NULL, nothing, NULL)) { fails++; break; }
        pthread_join(th, NULL);
    }
    per_op("thread create + join", now_ns() - t, n);

    n = 1000000; t = now_ns();
    for (long i = 0; i < n; i++) { pthread_mutex_lock(&mtx); sink++; pthread_mutex_unlock(&mtx); }
    per_op("mutex lock+unlock (free)", now_ns() - t, n);

    {
        pthread_t th[4];
        shared_count = 0;
        t = now_ns();
        for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, adder, NULL);
        for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
        per_op("mutex 4 threads (per op)", now_ns() - t, 4L * CONTENDED_EACH);
        if (shared_count != 4L * CONTENDED_EACH) fails++;
    }

    {
        pthread_t th;
        turn = 0;
        pthread_create(&th, NULL, ponger, NULL);
        t = now_ns();
        for (int i = 0; i < PINGS; i++) {
            pthread_mutex_lock(&pm);
            turn = 1;
            pthread_cond_signal(&pc);
            while (turn != 0) pthread_cond_wait(&pc, &pm);
            pthread_mutex_unlock(&pm);
        }
        per_op("cond ping-pong round trip", now_ns() - t, PINGS);
        pthread_join(th, NULL);
    }

    n = 1000000; t = now_ns();
    for (long i = 0; i < n; i++) { void* p = malloc(64); escape(p); free(p); }
    per_op("malloc+free 64 B", now_ns() - t, n);

    {
        enum { K = 1000 };
        static void* ps[K];
        t = now_ns();
        for (int r = 0; r < 100; r++) {
            for (int i = 0; i < K; i++) { ps[i] = malloc(16 + (i * 37) % 2000); escape(ps[i]); }
            for (int i = 0; i < K; i++) free(ps[(i * 7) % K]);
        }
        per_op("malloc+free mixed sizes", now_ns() - t, 100L * K);
    }

    n = 2000; t = now_ns();
    for (long i = 0; i < n; i++) { char* p = malloc(256 << 10); escape(p); p[0] = 1; p[(256 << 10) - 1] = 2; sink += p[0]; free(p); }
    per_op("malloc+free 256 KB", now_ns() - t, n);

    {
        size_t sz = 64u << 20;
        t = now_ns();
        char* p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) { fails++; }
        else {
            for (size_t o = 0; o < sz; o += 4096) p[o] = (char)o;
            double t2 = now_ns();
            per_op("first touch, per 4 KB page", t2 - t, (long)(sz / 4096));
            t = now_ns();
            munmap(p, sz);
            per_op("munmap 64 MB", now_ns() - t, 1);
        }
    }

    t = now_ns();
    memset(big, pass, BIG);
    escape(big);
    mb_s("memset 16 MB", BIG, now_ns() - t);
    {
        unsigned char* dst = malloc(BIG);
        memcpy(dst, big, BIG);   // touch the pages first
        escape(dst);
        t = now_ns();
        memcpy(dst, big, BIG);
        escape(dst);
        mb_s("memcpy 16 MB", BIG, now_ns() - t);
        free(dst);
    }

    t = now_ns();
    if (!write_file(TESTFILE, 3 + pass, FILESZ)) fails++;
    mb_s("file write 4 MB (close)", FILESZ, now_ns() - t);

    for (int r = 0; r < 2; r++) {
        t = now_ns();
        FILE* f = fopen(TESTFILE, "rb");
        size_t got = f ? fread(big, 1, FILESZ, f) : 0;
        if (f) fclose(f);
        mb_s(r == 0 ? "file read 4 MB (first)" : "file read 4 MB (again)", FILESZ, now_ns() - t);
        if (got != FILESZ || ((unsigned*)big)[12345] != 12345u * 2654435761u + 3 + pass) fails++;
    }

    if (!write_file(SMALLFILE, 9, 512)) fails++;
    n = 10000; t = now_ns();
    for (long i = 0; i < n; i++) {
        int fd = open(SMALLFILE, O_RDONLY);
        if (fd < 0) { fails++; break; }
        sink += read(fd, big, 512);
        close(fd);
    }
    per_op("open+read 512 B+close", now_ns() - t, n);

    n = 20000; t = now_ns();
    for (long i = 0; i < n; i++) { struct stat st; if (stat(SMALLFILE, &st) == 0) sink += st.st_size; }
    per_op("stat", now_ns() - t, n);

    t = now_ns();
    for (int i = 0; i < 20; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "%sCMPF%02d.BIN", TESTFILE[0] == '/' ? "/mnt/" : "", i);
        if (!write_file(nm, i, 4096)) fails++;
    }
    per_op("create+write 4 KB+close", now_ns() - t, 20);
    t = now_ns();
    for (int i = 0; i < 20; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "%sCMPF%02d.BIN", TESTFILE[0] == '/' ? "/mnt/" : "", i);
        if (px_unlink(nm) != 0) fails++;
    }
    per_op("unlink", now_ns() - t, 20);

    n = 100; t = now_ns();
    for (long i = 0; i < n; i++) { struct timespec ts = { 0, 1000000 }; nanosleep(&ts, NULL); }
    per_op("nanosleep 1 ms (actual)", now_ns() - t, n);
    sync_items(pass);
}

int main(void) {
#ifdef CMP_LINUX
    mkdir("/dev", 0755);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    // Ubuntu builds the AHCI driver as a module: load the two the initrd carries
    for (int i = 0; i < 2; i++) {
        int fd = open(i == 0 ? "/libahci.ko.zst" : "/ahci.ko.zst", O_RDONLY);
        if (fd >= 0) { syscall(SYS_finit_module, fd, "", 4 /* MODULE_INIT_COMPRESSED_FILE */); close(fd); }
    }
    mkdir("/mnt", 0755);
    int mounted = 0;
    for (int tries = 0; tries < 100 && !mounted; tries++) {
        mounted = mount("/dev/sda", "/mnt", "ext4", 0, NULL) == 0 ||
                  mount("/dev/sda", "/mnt", "vfat", 0, NULL) == 0;
        if (!mounted) usleep(50000);
    }
    if (!mounted) printf("CMP no test disk\n");
#endif
    big = malloc(BIG);
    memset(big, 1, BIG);
    printf("CMP cores %ld\n", sysconf(_SC_NPROCESSORS_ONLN));
    for (int p = 0; p < PASSES; p++) one_pass(p);
    px_unlink(TESTFILE);
    px_unlink(SMALLFILE);
    for (int i = 0; i < lines; i++) {
        if (line[i].mbs) printf("CMP %-36s %12.0f MB/s\n", line[i].what, line[i].v);
        else if (line[i].v >= 100000) printf("CMP %-36s %12.1f us\n", line[i].what, line[i].v / 1000);
        else printf("CMP %-36s %12.1f ns\n", line[i].what, line[i].v);
    }
    printf("CMP failures %d\n", fails);
#ifdef CMP_LINUX
    fflush(stdout);
    sync();
    reboot(RB_POWER_OFF);
#endif
    return fails != 0;
}

// fsync before close: when it returns, the file is safe from a power cut
// (Linux: the same with its page cache, what the old "(to disk)" lines did)
__attribute__((noinline)) static int write_file_sync(const char* name, unsigned seed, unsigned size) {
    for (unsigned i = 0; i < size / 4; i++) ((unsigned*)big)[i] = i * 2654435761u + seed;
    FILE* f = fopen(name, "wb");
    if (!f) return 0;
    size_t n = fwrite(big, 1, size, f);
    fflush(f);
    int ok = fsync(fileno(f)) == 0;
    ok &= fclose(f) == 0 && n == size;
    return ok;
}

__attribute__((noinline)) static void sync_items(int pass) {
    double t = now_ns();
    if (!write_file_sync(TESTFILE, 3 + pass, FILESZ)) fails++;
    mb_s("file write 4 MB + fsync", FILESZ, now_ns() - t);
    t = now_ns();
    for (int i = 0; i < 20; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "%sCMPS%02d.BIN", TESTFILE[0] == '/' ? "/mnt/" : "", i);
        if (!write_file_sync(nm, i, 4096)) fails++;
    }
    per_op("create+write 4 KB+fsync", now_ns() - t, 20);
    for (int i = 0; i < 20; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "%sCMPS%02d.BIN", TESTFILE[0] == '/' ? "/mnt/" : "", i);
        if (px_unlink(nm) != 0) fails++;
    }
}

#ifndef CMP_LINUX
// Filler: the code above made this file 0x440 bytes longer, which moved the
// C library behind it by an odd amount: with an unchanged kernel,
// malloc+free 256 KB timed 6% slower under QEMU (the old binary on the new
// kernel was level). With these the library's code and variables land
// whole pages further on, at the same place within their pages as before.
__attribute__((naked, used)) static void cmp_layout_pad(void) {
    __asm__ volatile(".fill 0xb40, 1, 0xcc");
}
__attribute__((used)) static const char cmp_rodata_pad[0x60] = { 1 };
#endif
