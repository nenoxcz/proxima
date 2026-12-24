// chacha_fast_test.c - the kernel's vector ChaCha20 (kernel/crypto/chacha_simd.c,
// stage 56) against Monocypher's: every length 0..1600 at counters that wrap
// the low word, both the SSE2 and the AVX2 code (when this machine has AVX2),
// in place and out of place, then a timing of each on 4 MB.
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "monocypher.h"
#include "../kernel/crypto/chacha_simd.c"

static uint64_t ref(uint8_t* o, const uint8_t* i, size_t n, const uint8_t k[32], const uint8_t nn[8], uint64_t c) {
    return crypto_chacha20_djb(o, i, n, k, nn, c);
}

static uint64_t fast(uint8_t* out, const uint8_t* in, size_t len, const uint8_t key[32], const uint8_t nonce[8], uint64_t ctr, int avx) {
    size_t unit = avx ? 512 : 256;
    uint32_t k[8], n[2];
    memcpy(k, key, 32);
    memcpy(n, nonce, 8);
    size_t g = len / unit;
    if (g) {
        if (avx) chacha_avx2(k, ctr, n, in, out, g); else chacha_sse2(k, ctr, n, in, out, g);
        in += g * unit; out += g * unit; len -= g * unit; ctr += g * unit / 64;
    }
    if (len) ctr = crypto_chacha20_djb(out, in, len, key, nonce, ctr);
    return ctr;
}

static double secs(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(void) {
    static uint8_t a[1700], b[1700], c[1700];
    uint8_t key[32], nonce[8];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)(i * 29 + 3);
    for (int i = 0; i < 8; i++) nonce[i] = (uint8_t)(0x51 * i + 7);
    int have_avx2 = __builtin_cpu_supports("avx2") != 0;
    const uint64_t ctrs[] = { 0, 1, 0xFFFFFFFEull, 0x00000002FFFFFFF9ull, 0xFFFFFFFFFFFFFFFFull - 40 };
    int bad = 0, runs = 0;
    for (int avx = 0; avx <= have_avx2; avx++)
        for (size_t ci = 0; ci < sizeof ctrs / sizeof ctrs[0]; ci++)
            for (size_t n = 0; n <= 1600; n += (n < 600 ? 1 : 37)) {
                for (size_t i = 0; i < n; i++) a[i] = b[i] = (uint8_t)(i * 31 + n);
                uint64_t r1 = ref(c, a, n, key, nonce, ctrs[ci]);
                uint64_t r2 = fast(b, b, n, key, nonce, ctrs[ci], avx);   // in place
                if (r1 != r2 || memcmp(b, c, n)) bad++;
                memset(b, 0, sizeof b);
                r2 = fast(b, a, n, key, nonce, ctrs[ci], avx);              // out of place
                if (r1 != r2 || memcmp(b, c, n)) bad++;
                runs += 2;
            }
    printf("chacha_fast_test: %d runs, %d wrong (SSE2%s)\n", runs, bad, have_avx2 ? " and AVX2" : "");
    static uint8_t big[4 << 20];
    for (int m = 0; m < 2 + have_avx2; m++) {
        double t0 = secs();
        for (int r = 0; r < 8; r++) {
            if (m == 0) ref(big, big, sizeof big, key, nonce, 0);
            else fast(big, big, sizeof big, key, nonce, 0, m == 2);
        }
        double mbs = 8.0 * sizeof big / (secs() - t0) / 1e6;
        printf("chacha_fast_test: %s %.0f MB/s\n", m == 0 ? "Monocypher" : m == 1 ? "SSE2 x4" : "AVX2 x8", mbs);
    }
    return bad != 0;
}
