// Host test for mlibc-proxima's string-x86_64.c (built with -DPX_HOST_TEST,
// so its functions are px_memcpy and so on). Checks both the SSE2 and the
// AVX2 versions against the host C library on random sizes, offsets and
// contents, with buffers that end right before an unmapped page so a load
// past the end would fault. `string_test bench` times both versions.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

void* px_memcpy(void*, const void*, size_t);
void* px_memmove(void*, const void*, size_t);
void* px_memset(void*, int, size_t);
int px_memcmp(const void*, const void*, size_t);
void* px_memchr(const void*, int, size_t);
size_t px_strlen(const char*);
char* px_strchr(const char*, int);
int px_strcmp(const char*, const char*);
extern int __px_avx2;
int __px_cpu_has_avx2(void);

#define AREA (64 * 1024)
static unsigned char* area;   // AREA bytes, then an unmapped page
static unsigned char* ref;
static uint64_t rng = 88172645463325252ULL;
static unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (unsigned)rng; }
static int sgn(int v) { return (v > 0) - (v < 0); }
static long fails;
#define CHECK(c, what) do { if (!(c)) { if (fails++ < 10) fprintf(stderr, "FAIL %s (avx2=%d)\n", what, __px_avx2); } } while (0)

static size_t pick_len(void) {
    unsigned k = rnd() % 8;
    if (k < 4) return rnd() % 70;
    if (k < 6) return rnd() % 600;
    return rnd() % 9000;
}

static void one_round(void) {
    size_t n = pick_len();
    // put the block at the very end of the mapping half the time
    size_t at = (rnd() & 1) ? AREA - n : rnd() % (AREA - n + 1);
    unsigned char* p = area + at;
    for (size_t i = 0; i < n; i++) p[i] = (unsigned char)(rnd() % 4 ? 'a' + rnd() % 3 : rnd());

    // memcpy into a separate buffer, also ending at the guard
    unsigned char* src = ref + (AREA - n);
    memcpy(src, p, n);
    unsigned char* dst = area + (rnd() % 2 ? AREA - n : (rnd() % (AREA - n + 1)));
    if (dst != p) {
        px_memcpy(dst, src, n);
        CHECK(memcmp(dst, src, n) == 0, "memcpy");
        memcpy(p, src, n);
    }
    // memmove inside the area, overlapping
    if (n > 1 && at >= 64) {
        size_t sh = rnd() % 64;
        unsigned char tmp[9000];
        memcpy(tmp, p, n);
        px_memmove(p - sh, p, n);
        CHECK(memcmp(p - sh, tmp, n) == 0, "memmove down");
        memcpy(p, tmp, n);
    }
    // memset
    unsigned char* q = area + (AREA - n);
    int c = (int)(rnd() & 0xFF);
    px_memset(q, c, n);
    size_t bad = 0;
    for (size_t i = 0; i < n; i++) bad += q[i] != (unsigned char)c;
    CHECK(bad == 0, "memset");
    memcpy(q, src, n);
    // memcmp, equal and with one byte changed
    unsigned char* a = area + (AREA - n);
    memcpy(ref, src, n);
    CHECK(px_memcmp(a, ref, n) == 0, "memcmp equal");
    if (n) {
        size_t k = rnd() % n;
        ref[k] ^= (unsigned char)(1 + rnd() % 255);
        CHECK(sgn(px_memcmp(a, ref, n)) == sgn(memcmp(a, ref, n)), "memcmp differ");
    }
    // memchr
    int ch = (rnd() & 1) ? 'a' + (int)(rnd() % 4) : (int)(rnd() & 0xFF);
    CHECK(px_memchr(a, ch, n) == memchr(a, ch, n), "memchr");
    // strlen, strchr, strcmp: a string that ends with its NUL on the last byte
    if (n) {
        unsigned char* str = area + (AREA - n);
        for (size_t i = 0; i < n - 1; i++) if (!str[i]) str[i] = 'z';
        str[n - 1] = 0;
        CHECK(px_strlen((char*)str) == strlen((char*)str), "strlen");
        CHECK(px_strchr((char*)str, ch) == strchr((char*)str, ch), "strchr");
        CHECK(px_strchr((char*)str, 0) == strchr((char*)str, 0), "strchr nul");
        unsigned char* s2 = ref + (AREA - n);
        memcpy(s2, str, n);
        CHECK(px_strcmp((char*)str, (char*)s2) == 0, "strcmp equal");
        if (n > 1) {
            s2[rnd() % (n - 1)] = (unsigned char)('a' + rnd() % 26);
            CHECK(sgn(px_strcmp((char*)str, (char*)s2)) == sgn(strcmp((char*)str, (char*)s2)), "strcmp");
        }
    }
}

static unsigned char* map_guarded(void) {
    long pg = sysconf(_SC_PAGESIZE);
    unsigned char* m = mmap(NULL, AREA + pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) { perror("mmap"); exit(1); }
    mprotect(m + AREA, pg, PROT_NONE);
    return m;
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static volatile size_t sink;

static void bench(void) {
    static unsigned char a[1 << 16], b[1 << 16];
    memset(a, 'x', sizeof a); a[sizeof a - 1] = 0;
    const size_t sizes[] = { 64, 256, 4096, 65535 };
    for (int v = 0; v <= 1; v++) {
        __px_avx2 = v;
        for (unsigned k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
            size_t n = sizes[k];
            long reps = (long)(200e6 / (double)n);
            double t;
            t = now(); for (long r = 0; r < reps; r++) { px_memcpy(b, a, n); __asm__ volatile("" ::: "memory"); }
            double cp = (now() - t) * 1e9 / reps;
            t = now(); for (long r = 0; r < reps; r++) { px_memset(b, r, n); __asm__ volatile("" ::: "memory"); }
            double st = (now() - t) * 1e9 / reps;
            memcpy(b, a, sizeof a);
            t = now(); for (long r = 0; r < reps; r++) { sink += (size_t)px_memcmp(a, b, n); __asm__ volatile("" ::: "memory"); }
            double cm = (now() - t) * 1e9 / reps;
            t = now(); for (long r = 0; r < reps; r++) { sink += (size_t)px_memchr(a, 'q', n); __asm__ volatile("" ::: "memory"); }
            double ch = (now() - t) * 1e9 / reps;
            a[n - 1] = 0;
            t = now(); for (long r = 0; r < reps; r++) { sink += px_strlen((char*)a); __asm__ volatile("" ::: "memory"); }
            double sl = (now() - t) * 1e9 / reps;
            a[n - 1] = 'x';
            printf("%s n=%5zu  memcpy %7.1f  memset %7.1f  memcmp %7.1f  memchr %7.1f  strlen %7.1f ns\n",
                   v ? "avx2" : "sse2", n, cp, st, cm, ch, sl);
        }
    }
}

int main(int argc, char** argv) {
    int has = __px_cpu_has_avx2();
    if (argc > 1 && strcmp(argv[1], "bench") == 0) {
        if (!has) { printf("no AVX2 on this CPU\n"); return 0; }
        bench();
        return 0;
    }
    area = map_guarded();
    ref = map_guarded();
    for (int v = 0; v <= has; v++) {
        __px_avx2 = v;
        for (int i = 0; i < 200000; i++) one_round();
    }
    printf("string_test: %s, %ld failures (AVX2 %s)\n", fails ? "FAILED" : "ok", fails,
           has ? "checked" : "not on this CPU, SSE2 only");
    return fails != 0;
}
