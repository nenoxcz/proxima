// poly1305_test.c - the kernel's 64-bit Poly1305 (kernel/include/poly1305_64.h,
// stage 58) against Monocypher's: random keys, every length 0..1100, the
// message fed whole and in random pieces, the RFC 8439 2.5.2 vector, and a
// timing of both on 4 MB.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "monocypher.h"
#include "poly1305_64.h"

static uint64_t rs = 88172645463325252ull;
static uint8_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint8_t)rs; }
static double secs(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(void) {
    int bad = 0, n = 0;
    static uint8_t msg[1200];
    for (int len = 0; len <= 1100; len++) {
        for (int rep = 0; rep < 4; rep++) {
            uint8_t key[32], a[16], b[16], c[16];
            for (int i = 0; i < 32; i++) key[i] = rnd();
            if (rep == 3) memset(key, 0xff, 32);           // the largest r and pad
            for (int i = 0; i < len; i++) msg[i] = rep == 2 ? 0xff : rnd();
            crypto_poly1305(a, msg, (size_t)len, key);
            px_poly_t p;
            px_poly_init(&p, key);
            px_poly_update(&p, msg, (size_t)len);
            px_poly_final(&p, b);
            px_poly_init(&p, key);
            for (int at = 0; at < len;) {
                int k = 1 + rnd() % 40;
                if (at + k > len) k = len - at;
                px_poly_update(&p, msg + at, (size_t)k);
                at += k;
            }
            px_poly_final(&p, c);
            if (memcmp(a, b, 16) || memcmp(a, c, 16)) { if (bad < 5) printf("poly1305_test: differs at length %d\n", len); bad++; }
            n++;
        }
    }
    // RFC 8439 2.5.2
    static const uint8_t k[32] = { 0x85,0xd6,0xbe,0x78,0x57,0x55,0x6d,0x33,0x7f,0x44,0x52,0xfe,0x42,0xd5,0x06,0xa8,
                                   0x01,0x03,0x80,0x8a,0xfb,0x0d,0xb2,0xfd,0x4a,0xbf,0xf6,0xaf,0x41,0x49,0xf5,0x1b };
    static const uint8_t want[16] = { 0xa8,0x06,0x1d,0xc1,0x30,0x51,0x36,0xc6,0xc2,0x2b,0x8b,0xaf,0x0c,0x01,0x27,0xa9 };
    const char* m = "Cryptographic Forum Research Group";
    uint8_t got[16];
    px_poly_t p;
    px_poly_init(&p, k);
    px_poly_update(&p, (const uint8_t*)m, strlen(m));
    px_poly_final(&p, got);
    if (memcmp(got, want, 16)) { printf("poly1305_test: RFC 8439 vector differs\n"); bad++; }
    n++;
    // timing
    size_t big = 4u << 20;
    uint8_t* buf = malloc(big);
    for (size_t i = 0; i < big; i++) buf[i] = (uint8_t)i;
    uint8_t mac[16];
    double t = secs();
    for (int r = 0; r < 8; r++) crypto_poly1305(mac, buf, big, k);
    double tm = secs() - t;
    t = secs();
    for (int r = 0; r < 8; r++) { px_poly_init(&p, k); px_poly_update(&p, buf, big); px_poly_final(&p, mac); }
    double tp = secs() - t;
    printf("poly1305_test: %d checks, %d differ\n", n, bad);
    printf("poly1305_test: Monocypher %.0f MB/s, 64-bit %.0f MB/s\n", 32.0 / tm, 32.0 / tp);
    free(buf);
    return bad != 0;
}
