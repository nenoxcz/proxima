// Fast string and memory functions for mlibc on Proxima OS (x86-64, SSE2).
//
// mlibc's generic versions are portable C: byte loops for strlen, strchr,
// memchr, memcmp and strcmp, and 8-byte words for memcpy and memset. SSE2 is
// part of every x86-64 CPU, so these use 16-byte vectors throughout; patch
// 0003 in ../../patches leaves the generic ones out of the build.
//
// Rules kept everywhere:
//  - a 16-byte load from a 16-aligned address never crosses a page, so the
//    string scans (which do not know their length) only ever load aligned
//    blocks, or unaligned ones checked to stay inside the page;
//  - no loop here may be turned back into a call to memcpy or memset by the
//    compiler (no_builtin below), since these are memcpy and memset.
//
// Built for the host with -DPX_HOST_TEST, every name gets a px_ prefix so
// the file can be checked against the host's C library (see README).
//
// CPU Hop: programs built for x86-64-v3 or newer (make CPU=v3, CPU=native
// on an AVX2 PC, ...) get 32-byte versions of the hot ones (memcpy up to 511
// bytes, memcmp, memchr, strlen, strchr). The Makefile builds this file a
// second time with -DPX_AVX2 for them and links that copy ahead of libc.a;
// the copy in libc.a is weak, so the AVX2 one takes its place. The kernel
// refuses such a program on a CPU without AVX2 (the ELF note), so no check
// runs at all: the default build keeps exactly the SSE2 code it had, and a
// v3 build pays nothing to pick. (A check at startup with a branch in every
// call was tried first: free on a real CPU, but under QEMU it made the cmp
// open+read and malloc 256 KB items about 5% slower.) memset stays on
// 16-byte stores: on a Xeon the 32-byte loop measured slower (4 KB 41 -> 57
// ns).
#include <stddef.h>
#include <stdint.h>

#ifdef PX_HOST_TEST
#define NAME(x) px_##x
#else
#define NAME(x) x
#endif

#define NB __attribute__((no_builtin("memcpy", "memmove", "memset")))
// The copy in libc.a is weak so that the -DPX_AVX2 copy can stand in for it
#if defined(PX_HOST_TEST) || defined(PX_AVX2)
#define API
#else
#define API __attribute__((weak))
#endif
#define AVX2 __attribute__((target("avx2")))

#if defined(PX_HOST_TEST)
int __px_avx2;                 // the test runs both versions: 1 picks the 32-byte ones
#define USE_AVX2 __px_avx2
#elif defined(PX_AVX2)
#define USE_AVX2 1
#else
#define USE_AVX2 0
#endif

#ifdef PX_HOST_TEST
static inline void px_cpuid(unsigned leaf, unsigned sub, unsigned r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}
// AVX2 in CPUID, and XCR0 saying the OS keeps XMM and YMM (bits 1 and 2)
int __px_cpu_has_avx2(void) {
    unsigned r[4];
    px_cpuid(0, 0, r);
    if (r[0] < 7) return 0;
    px_cpuid(1, 0, r);
    if ((r[2] & (1u << 27 | 1u << 28)) != (1u << 27 | 1u << 28)) return 0;   // OSXSAVE, AVX
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6) != 6) return 0;
    px_cpuid(7, 0, r);
    return (r[1] >> 5) & 1;
}
#endif

// mlibc builds with -nostdinc, so no <emmintrin.h>: plain compiler vectors
// (== gives 0 or -1 per byte, pmovmskb gathers the top bits)
typedef char v16 __attribute__((vector_size(16)));
typedef char v16a __attribute__((vector_size(16), aligned(16)));
static inline v16 ld(const void* p) { v16 v; __builtin_memcpy(&v, p, 16); return v; }
static inline v16 lda(const void* p) { return *(const v16a*)p; }   // 16-aligned p
static inline void st(void* p, v16 v) { __builtin_memcpy(p, &v, 16); }
static inline v16 splat(int c) { return (v16){0} + (char)c; }
static inline unsigned mask(v16 v) { return (unsigned)__builtin_ia32_pmovmskb128(v); }
static inline v16 eq(v16 a, v16 b) { return (v16)(a == b); }
static inline uint64_t ld8(const void* p) { uint64_t v; __builtin_memcpy(&v, p, 8); return v; }
static inline void st8(void* p, uint64_t v) { __builtin_memcpy(p, &v, 8); }
static inline uint32_t ld4(const void* p) { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
static inline void st4(void* p, uint32_t v) { __builtin_memcpy(p, &v, 4); }
static inline uint16_t ld2(const void* p) { uint16_t v; __builtin_memcpy(&v, p, 2); return v; }
static inline void st2(void* p, uint16_t v) { __builtin_memcpy(p, &v, 2); }

typedef char v32 __attribute__((vector_size(32)));
typedef char v32a __attribute__((vector_size(32), aligned(32)));
AVX2 static inline v32 ld32(const void* p) { v32 v; __builtin_memcpy(&v, p, 32); return v; }
AVX2 static inline v32 lda32(const void* p) { return *(const v32a*)p; }   // 32-aligned p
AVX2 static inline void st32(void* p, v32 v) { __builtin_memcpy(p, &v, 32); }
AVX2 static inline v32 splat32(int c) { return (v32){0} + (char)c; }
AVX2 static inline unsigned mask32(v32 v) { return (unsigned)__builtin_ia32_pmovmskb256(v); }
AVX2 static inline v32 eq32(v32 a, v32 b) { return (v32)(a == b); }

// Up to 32 bytes: load everything first, then store, so any overlap is fine
static inline void copy_small(unsigned char* d, const unsigned char* s, size_t n) {
    if (n >= 16) {
        v16 a = ld(s), b = ld(s + n - 16);
        st(d, a); st(d + n - 16, b);
    } else if (n >= 8) {
        uint64_t a = ld8(s), b = ld8(s + n - 8);
        st8(d, a); st8(d + n - 8, b);
    } else if (n >= 4) {
        uint32_t a = ld4(s), b = ld4(s + n - 4);
        st4(d, a); st4(d + n - 4, b);
    } else if (n >= 2) {
        uint16_t a = ld2(s), b = ld2(s + n - 2);
        st2(d, a); st2(d + n - 2, b);
    } else if (n) {
        *d = *s;
    }
}

// Forward copy of more than 32 bytes. Safe when d < s even if they overlap:
// every block is loaded before anything at or above it is stored, and the
// last 16 bytes are loaded before the loop starts.
NB static void copy_fwd(unsigned char* d, const unsigned char* s, size_t n) {
    v16 tail = ld(s + n - 16);
    unsigned char* end = d + n - 16;
    if (n >= 512 && (d + n <= s || s + n <= d)) {
        // Large and not overlapping: the CPU's string copy (fast strings on
        // real hardware, and much the fastest path under QEMU too): whole
        // words up to at least n - 16, then the last 16 bytes on top.
        size_t q = (n - 16 + 7) / 8;
        __asm__ volatile("rep movsq" : "+D"(d), "+S"(s), "+c"(q) : : "memory");
        st(end, tail);
        return;
    }
    size_t i = 0;
    for (; i + 64 <= n - 16; i += 64) {
        v16 a = ld(s + i), b = ld(s + i + 16), c = ld(s + i + 32), e = ld(s + i + 48);
        st(d + i, a); st(d + i + 16, b); st(d + i + 32, c); st(d + i + 48, e);
    }
    for (; i < n - 16; i += 16) st(d + i, ld(s + i));
    st(end, tail);
}


// --- 32-byte versions (CPU Hop), used in the -DPX_AVX2 copy ----------------

// Forward copy of 33..511 bytes that do not overlap (memcpy only)
NB AVX2 static void copy_mid_avx2(unsigned char* d, const unsigned char* s, size_t n) {
    v32 tail = ld32(s + n - 32);
    size_t i = 0;
    for (; i + 128 <= n - 32; i += 128) {
        v32 a = ld32(s + i), b = ld32(s + i + 32), c = ld32(s + i + 64), e = ld32(s + i + 96);
        st32(d + i, a); st32(d + i + 32, b); st32(d + i + 64, c); st32(d + i + 96, e);
    }
    for (; i < n - 32; i += 32) st32(d + i, ld32(s + i));
    st32(d + n - 32, tail);
}

AVX2 static int cmp_avx2(const unsigned char* x, const unsigned char* y, size_t n) {
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        unsigned m = mask32(eq32(ld32(x + i), ld32(y + i)));
        if (m != 0xFFFFFFFFu) {
            unsigned k = (unsigned)__builtin_ctz(~m);
            return x[i + k] < y[i + k] ? -1 : 1;
        }
    }
    if (i + 16 <= n) {
        unsigned m = mask(eq(ld(x + i), ld(y + i)));
        if (m != 0xFFFF) {
            unsigned k = (unsigned)__builtin_ctz(~m);
            return x[i + k] < y[i + k] ? -1 : 1;
        }
        i += 16;
    }
    for (; i < n; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

// The scans load only 32-aligned blocks, which never cross a page
AVX2 static void* chr_avx2(const unsigned char* p, int c, size_t n) {
    v32 cv = splat32(c);
    uintptr_t off = (uintptr_t)p & 31;
    const unsigned char* blk = p - off;
    unsigned m = mask32(eq32(lda32(blk), cv)) >> off;
    if (m) {
        unsigned k = (unsigned)__builtin_ctz(m);
        return k < n ? (void*)(p + k) : NULL;
    }
    size_t seen = 32 - off;
    for (blk += 32; seen < n; blk += 32, seen += 32) {
        m = mask32(eq32(lda32(blk), cv));
        if (m) {
            unsigned k = (unsigned)__builtin_ctz(m);
            return seen + k < n ? (void*)(blk + k) : NULL;
        }
    }
    return NULL;
}

AVX2 static size_t len_avx2(const char* s) {
    v32 z = splat32(0);
    uintptr_t off = (uintptr_t)s & 31;
    const char* blk = s - off;
    unsigned m = mask32(eq32(lda32(blk), z)) >> off;
    if (m) return __builtin_ctz(m);
    for (;;) {
        blk += 32;
        m = mask32(eq32(lda32(blk), z));
        if (m) return (size_t)(blk - s) + __builtin_ctz(m);
    }
}

AVX2 static char* strchr_avx2(const char* s, int c) {
    v32 z = splat32(0), cv = splat32(c);
    uintptr_t off = (uintptr_t)s & 31;
    const char* blk = s - off;
    v32 v = lda32(blk);
    unsigned m = mask32(eq32(v, z) | eq32(v, cv)) >> off;
    const char* base = s;
    while (!m) {
        blk += 32;
        v = lda32(blk);
        m = mask32(eq32(v, z) | eq32(v, cv));
        base = blk;
    }
    const char* hit = base + __builtin_ctz(m);
    return *hit == (char)c ? (char*)hit : NULL;
}

NB API void* NAME(memcpy)(void* restrict dest, const void* restrict src, size_t n) {
    unsigned char* d = dest;
    const unsigned char* s = src;
    if (n <= 32) { copy_small(d, s, n); return dest; }
    if (USE_AVX2 && n < 512) { copy_mid_avx2(d, s, n); return dest; }
    copy_fwd(d, s, n);
    return dest;
}

NB API void* NAME(memmove)(void* dest, const void* src, size_t n) {
    unsigned char* d = dest;
    const unsigned char* s = src;
    if (n <= 32) { copy_small(d, s, n); return dest; }
    if ((uintptr_t)d - (uintptr_t)s >= n) {    // d below s, or no overlap
        copy_fwd(d, s, n);
        return dest;
    }
    // d above s and overlapping: copy from the top down
    v16 head = ld(s);
    size_t i = n;
    while (i > 16 + 64) {
        v16 a = ld(s + i - 16), b = ld(s + i - 32), c = ld(s + i - 48), e = ld(s + i - 64);
        st(d + i - 16, a); st(d + i - 32, b); st(d + i - 48, c); st(d + i - 64, e);
        i -= 64;
    }
    while (i > 16) { st(d + i - 16, ld(s + i - 16)); i -= 16; }
    st(d, head);
    return dest;
}

NB API void* NAME(memset)(void* dest, int c, size_t n) {
    unsigned char* d = dest;
    unsigned char b = (unsigned char)c;
    if (n < 16) {
        uint64_t v = 0x0101010101010101ULL * b;
        if (n >= 8) { st8(d, v); st8(d + n - 8, v); }
        else if (n >= 4) { st4(d, (uint32_t)v); st4(d + n - 4, (uint32_t)v); }
        else if (n >= 2) { st2(d, (uint16_t)v); st2(d + n - 2, (uint16_t)v); }
        else if (n) *d = b;
        return dest;
    }
    v16 v = splat(b);
    st(d + n - 16, v);
    size_t i = 0;
    for (; i + 64 <= n; i += 64) { st(d + i, v); st(d + i + 16, v); st(d + i + 32, v); st(d + i + 48, v); }
    for (; i + 16 <= n; i += 16) st(d + i, v);
    return dest;
}

API int NAME(memcmp)(const void* a, const void* b, size_t n) {
    const unsigned char* x = a;
    const unsigned char* y = b;
    if (USE_AVX2 && n >= 32) return cmp_avx2(x, y, n);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        unsigned m = mask(eq(ld(x + i), ld(y + i)));
        if (m != 0xFFFF) {
            unsigned k = (unsigned)__builtin_ctz(~m);
            return x[i + k] < y[i + k] ? -1 : 1;
        }
    }
    for (; i < n; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

API void* NAME(memchr)(const void* s, int c, size_t n) {
    if (!n) return NULL;
    const unsigned char* p = s;
    if (USE_AVX2) return chr_avx2(p, c, n);
    v16 cv = splat(c);
    uintptr_t off = (uintptr_t)p & 15;
    const unsigned char* blk = p - off;        // aligned: stays in its page
    unsigned m = mask(eq(lda(blk), cv)) >> off;
    if (m) {
        unsigned k = (unsigned)__builtin_ctz(m);
        return k < n ? (void*)(p + k) : NULL;
    }
    size_t seen = 16 - off;
    for (blk += 16; seen < n; blk += 16, seen += 16) {
        m = mask(eq(lda(blk), cv));
        if (m) {
            unsigned k = (unsigned)__builtin_ctz(m);
            return seen + k < n ? (void*)(blk + k) : NULL;
        }
    }
    return NULL;
}

API size_t NAME(strlen)(const char* s) {
    if (USE_AVX2) return len_avx2(s);
    v16 z = splat(0);
    uintptr_t off = (uintptr_t)s & 15;
    const char* blk = s - off;
    unsigned m = mask(eq(lda(blk), z)) >> off;
    if (m) return __builtin_ctz(m);
    for (;;) {
        blk += 16;
        m = mask(eq(lda(blk), z));
        if (m) return (size_t)(blk - s) + __builtin_ctz(m);
    }
}

API char* NAME(strchr)(const char* s, int c) {
    if (USE_AVX2) return strchr_avx2(s, c);
    v16 z = splat(0), cv = splat(c);
    uintptr_t off = (uintptr_t)s & 15;
    const char* blk = s - off;
    v16 v = lda(blk);
    unsigned m = mask(eq(v, z) | eq(v, cv)) >> off;
    const char* base = s;
    while (!m) {
        blk += 16;
        v = lda(blk);
        m = mask(eq(v, z) | eq(v, cv));
        base = blk;
    }
    const char* hit = base + __builtin_ctz(m);
    return *hit == (char)c ? (char*)hit : NULL;
}

API int NAME(strcmp)(const char* a, const char* b) {
    const unsigned char* x = (const unsigned char*)a;
    const unsigned char* y = (const unsigned char*)b;
    v16 z = splat(0);
    for (;;) {
        // Sixteen bytes at a time while neither load can reach the next page
        if (((uintptr_t)x & 4095) <= 4096 - 16 && ((uintptr_t)y & 4095) <= 4096 - 16) {
            v16 va = ld(x), vb = ld(y);
            unsigned m = mask(eq(va, z) | ~eq(va, vb));
            if (m) {
                unsigned k = (unsigned)__builtin_ctz(m);
                return (int)x[k] - (int)y[k];
            }
            x += 16; y += 16;
        } else {
            if (*x != *y || !*x) return (int)*x - (int)*y;
            x++; y++;
        }
    }
}
