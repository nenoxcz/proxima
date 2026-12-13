// matmul_core.h - one matrix-multiply test shared by Proxima (user/matmul.c)
// and Linux (tools/linux-compare/lmatmul.c), so both run the same code.
//
// C = A x B for N x N floats, rows split between threads. Three builds of
// the same loop: scalar (vectorizing off), SSE2 (the default for x86-64)
// and AVX2 + FMA (only if the CPU and the OS turned AVX on).
//
// The includer defines: MM_NOW_MS(), MM_ALLOC(bytes), mm_thread_t,
// MM_START(t, fn, arg), MM_JOIN(t), MM_NCPU(), MM_LINE(text).
#define MM_N 256
#define MM_MAXT 8

static float* mm_a;
static float* mm_b;
static float* mm_c;
static float* mm_ref;

#define MM_ROWS_BODY                                                        \
    for (int i = r0; i < r1; i++) {                                         \
        float* c = mm_c + i * MM_N;                                         \
        for (int j = 0; j < MM_N; j++) c[j] = 0;                            \
        for (int k = 0; k < MM_N; k++) {                                    \
            float a = mm_a[i * MM_N + k];                                   \
            const float* b = mm_b + k * MM_N;                               \
            MM_PRAGMA                                                       \
            for (int j = 0; j < MM_N; j++) c[j] += a * b[j];                \
        }                                                                   \
    }

#define MM_PRAGMA _Pragma("clang loop vectorize(disable) interleave(disable)")
__attribute__((noinline)) static void mm_rows_scalar(int r0, int r1) { MM_ROWS_BODY }
#undef MM_PRAGMA
#define MM_PRAGMA
__attribute__((noinline)) static void mm_rows_sse(int r0, int r1) { MM_ROWS_BODY }
__attribute__((noinline, target("avx2,fma"))) static void mm_rows_avx(int r0, int r1) { MM_ROWS_BODY }

typedef struct { int kind, r0, r1, reps; } mm_job_t;

static void mm_work(void* arg) {
    mm_job_t* j = (mm_job_t*)arg;
    for (int r = 0; r < j->reps; r++) {
        if (j->kind == 0) mm_rows_scalar(j->r0, j->r1);
        else if (j->kind == 1) mm_rows_sse(j->r0, j->r1);
        else mm_rows_avx(j->r0, j->r1);
    }
}

static inline void mm_cpuid(unsigned leaf, unsigned sub, unsigned r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

// AVX2 and FMA in the CPU, and the OS saves the YMM registers (XCR0 bits 1, 2)
static int mm_have_avx2(void) {
    unsigned r[4];
    mm_cpuid(1, 0, r);
    if (!(r[2] & (1u << 27)) || !(r[2] & (1u << 28)) || !(r[2] & (1u << 12))) return 0;
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6) != 6) return 0;
    mm_cpuid(7, 0, r);
    return (r[1] >> 5) & 1;
}

static void mm_fmt(char* b, int* n, const char* s) { while (*s) b[(*n)++] = *s++; }
static void mm_num(char* b, int* n, unsigned long v) {
    char t[24]; int k = 0;
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) b[(*n)++] = t[--k];
}

// Run kind on nt threads, reps multiplies each; returns ms
static long mm_run(int kind, int nt, int reps) {
    mm_job_t job[MM_MAXT];
    mm_thread_t th[MM_MAXT];
    for (int t = 0; t < nt; t++) {
        job[t].kind = kind; job[t].reps = reps;
        job[t].r0 = MM_N * t / nt; job[t].r1 = MM_N * (t + 1) / nt;
    }
    long t0 = MM_NOW_MS();
    for (int t = 1; t < nt; t++) MM_START(&th[t], mm_work, &job[t]);
    mm_work(&job[0]);
    for (int t = 1; t < nt; t++) MM_JOIN(&th[t]);
    long ms = MM_NOW_MS() - t0;
    return ms;
}

// Largest difference from the scalar answer, in millionths of the value
static unsigned long mm_check(void) {
    unsigned long worst = 0;
    for (int i = 0; i < MM_N * MM_N; i++) {
        float d = mm_c[i] - mm_ref[i], m = mm_ref[i] < 0 ? -mm_ref[i] : mm_ref[i];
        if (d < 0) d = -d;
        unsigned long ppm = m > 1e-6f ? (unsigned long)(d / m * 1e6f) : 0;
        if (ppm > worst) worst = ppm;
    }
    return worst;
}

static void mm_main(const char* os) {
    static const char* names[3] = { "scalar", "sse2", "avx2+fma" };
    char b[160]; int n;
    unsigned long bytes = (unsigned long)MM_N * MM_N * sizeof(float);
    mm_a = (float*)MM_ALLOC(bytes); mm_b = (float*)MM_ALLOC(bytes);
    mm_c = (float*)MM_ALLOC(bytes); mm_ref = (float*)MM_ALLOC(bytes);
    if (!mm_a || !mm_b || !mm_c || !mm_ref) { MM_LINE("MM no memory\n"); return; }
    unsigned s = 12345;
    for (int i = 0; i < MM_N * MM_N; i++) {
        // Values with many bits, so sums round like real data. (QEMU's
        // emulated float is much slower while no rounding has happened yet,
        // which would make the test measure that instead of the OS.)
        s = s * 1103515245u + 12345u; mm_a[i] = (float)((s >> 8) & 0xFFFF) / 40961.0f - 0.8f;
        s = s * 1103515245u + 12345u; mm_b[i] = (float)((s >> 8) & 0xFFFF) / 40961.0f - 0.8f;
    }
    mm_rows_scalar(0, MM_N);
    for (int i = 0; i < MM_N * MM_N; i++) mm_ref[i] = mm_c[i];

    int ncpu = (int)MM_NCPU();
    if (ncpu < 1) ncpu = 1;
    if (ncpu > MM_MAXT) ncpu = MM_MAXT;
    int avx = mm_have_avx2();
    n = 0; mm_fmt(b, &n, "MM "); mm_fmt(b, &n, os); mm_fmt(b, &n, " N="); mm_num(b, &n, MM_N);
    mm_fmt(b, &n, " cores "); mm_num(b, &n, (unsigned long)ncpu);
    mm_fmt(b, &n, avx ? " avx2 yes\n" : " avx2 no\n"); b[n] = 0; MM_LINE(b);

    double flop = 2.0 * MM_N * MM_N * MM_N;
    for (int kind = 0; kind < 3; kind++) {
        if (kind == 2 && !avx) continue;
        // Repeats so one timing lasts about 400 ms on one thread
        long one = mm_run(kind, 1, 1);
        int reps = one > 0 ? (int)(400 / one) : 400;
        if (reps < 1) reps = 1;
        unsigned long ppm = mm_check();
        for (int nt = 1; nt <= ncpu; nt *= 2) {
            long best = 0x7FFFFFFF;
            for (int k = 0; k < 3; k++) { long ms = mm_run(kind, nt, reps * nt); if (ms < best) best = ms; }
            if (best < 1) best = 1;
            unsigned long mflops = (unsigned long)(flop * reps * nt / ((double)best * 1000.0));
            n = 0; mm_fmt(b, &n, "MM "); mm_fmt(b, &n, names[kind]);
            mm_fmt(b, &n, " threads "); mm_num(b, &n, (unsigned long)nt);
            mm_fmt(b, &n, ": "); mm_num(b, &n, mflops); mm_fmt(b, &n, " MFLOPS (");
            mm_num(b, &n, (unsigned long)best); mm_fmt(b, &n, " ms, "); mm_num(b, &n, (unsigned long)(reps * nt));
            mm_fmt(b, &n, " runs) diff "); mm_num(b, &n, ppm); mm_fmt(b, &n, " ppm\n"); b[n] = 0;
            MM_LINE(b);
            if (nt * 2 > ncpu && nt != ncpu) nt = ncpu / 2;   // also try the full count
        }
    }
    MM_LINE("MM done\n");
}
