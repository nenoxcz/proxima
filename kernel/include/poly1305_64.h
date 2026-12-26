// Poly1305 (RFC 8439) with 64-bit limbs (stage 58, fs/fcrypt.c): three limbs
// of 44, 44 and 42 bits and 64x64->128 products, the layout of Andrew Moon's
// poly1305-donna (public domain / MIT). Written for this kernel; checked
// against Monocypher's crypto_poly1305 by tests/poly1305_test.c. About twice
// Monocypher's 32-bit code in QEMU, where the MAC of a sealed file is paid.
#ifndef PROXIMA_POLY1305_64_H
#define PROXIMA_POLY1305_64_H
#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint64_t r[3], h[3], pad[2];
    uint8_t buf[16];
    uint32_t left;
} px_poly_t;

#define PXP_M44 0xfffffffffffull
#define PXP_M42 0x3ffffffffffull

static inline uint64_t pxp_le64(const uint8_t* p) {
    return (uint64_t)p[0] | (uint64_t)p[1] << 8 | (uint64_t)p[2] << 16 | (uint64_t)p[3] << 24 |
           (uint64_t)p[4] << 32 | (uint64_t)p[5] << 40 | (uint64_t)p[6] << 48 | (uint64_t)p[7] << 56;
}

static inline void px_poly_init(px_poly_t* p, const uint8_t key[32]) {
    uint64_t t0 = pxp_le64(key), t1 = pxp_le64(key + 8);
    p->r[0] = t0 & 0xffc0fffffffull;
    p->r[1] = ((t0 >> 44) | (t1 << 20)) & 0xfffffc0ffffull;
    p->r[2] = (t1 >> 24) & 0x00ffffffc0full;
    p->h[0] = p->h[1] = p->h[2] = 0;
    p->pad[0] = pxp_le64(key + 16);
    p->pad[1] = pxp_le64(key + 24);
    p->left = 0;
}

static inline void px_poly_blocks(px_poly_t* p, const uint8_t* m, size_t n, uint64_t hibit) {
    uint64_t r0 = p->r[0], r1 = p->r[1], r2 = p->r[2];
    uint64_t s1 = r1 * (5 << 2), s2 = r2 * (5 << 2);
    uint64_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2];
    while (n >= 16) {
        uint64_t t0 = pxp_le64(m), t1 = pxp_le64(m + 8);
        h0 += t0 & PXP_M44;
        h1 += ((t0 >> 44) | (t1 << 20)) & PXP_M44;
        h2 += ((t1 >> 24) & PXP_M42) | hibit;
        unsigned __int128 d0 = (unsigned __int128)h0 * r0 + (unsigned __int128)h1 * s2 + (unsigned __int128)h2 * s1;
        unsigned __int128 d1 = (unsigned __int128)h0 * r1 + (unsigned __int128)h1 * r0 + (unsigned __int128)h2 * s2;
        unsigned __int128 d2 = (unsigned __int128)h0 * r2 + (unsigned __int128)h1 * r1 + (unsigned __int128)h2 * r0;
        uint64_t c = (uint64_t)(d0 >> 44); h0 = (uint64_t)d0 & PXP_M44;
        d1 += c; c = (uint64_t)(d1 >> 44); h1 = (uint64_t)d1 & PXP_M44;
        d2 += c; c = (uint64_t)(d2 >> 42); h2 = (uint64_t)d2 & PXP_M42;
        h0 += c * 5; c = h0 >> 44; h0 &= PXP_M44;
        h1 += c;
        m += 16;
        n -= 16;
    }
    p->h[0] = h0; p->h[1] = h1; p->h[2] = h2;
}

static inline void px_poly_update(px_poly_t* p, const uint8_t* m, size_t n) {
    if (p->left) {
        while (n && p->left < 16) { p->buf[p->left++] = *m++; n--; }
        if (p->left < 16) return;
        px_poly_blocks(p, p->buf, 16, 1ull << 40);
        p->left = 0;
    }
    size_t whole = n & ~(size_t)15;
    if (whole) px_poly_blocks(p, m, whole, 1ull << 40);
    m += whole;
    n -= whole;
    while (n--) p->buf[p->left++] = *m++;
}

static inline void px_poly_final(px_poly_t* p, uint8_t mac[16]) {
    if (p->left) {
        uint32_t i = p->left;
        p->buf[i++] = 1;
        while (i < 16) p->buf[i++] = 0;
        px_poly_blocks(p, p->buf, 16, 0);
    }
    uint64_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], c;
    c = h1 >> 44; h1 &= PXP_M44; h2 += c;
    c = h2 >> 42; h2 &= PXP_M42; h0 += c * 5;
    c = h0 >> 44; h0 &= PXP_M44; h1 += c;
    c = h1 >> 44; h1 &= PXP_M44; h2 += c;
    c = h2 >> 42; h2 &= PXP_M42; h0 += c * 5;
    c = h0 >> 44; h0 &= PXP_M44; h1 += c;
    // h + -p: keep it when it does not go below zero (h >= p)
    uint64_t g0 = h0 + 5; c = g0 >> 44; g0 &= PXP_M44;
    uint64_t g1 = h1 + c; c = g1 >> 44; g1 &= PXP_M44;
    uint64_t g2 = h2 + c - (1ull << 42);
    c = (g2 >> 63) - 1;                  // all ones when g2 did not go negative
    g0 &= c; g1 &= c; g2 &= c;
    c = ~c;
    h0 = (h0 & c) | g0; h1 = (h1 & c) | g1; h2 = (h2 & c) | g2;
    uint64_t t0 = p->pad[0], t1 = p->pad[1];
    h0 += t0 & PXP_M44; c = h0 >> 44; h0 &= PXP_M44;
    h1 += (((t0 >> 44) | (t1 << 20)) & PXP_M44) + c; c = h1 >> 44; h1 &= PXP_M44;
    h2 += ((t1 >> 24) & PXP_M42) + c; h2 &= PXP_M42;
    h0 = h0 | (h1 << 44);
    h1 = (h1 >> 20) | (h2 << 24);
    for (int i = 0; i < 8; i++) { mac[i] = (uint8_t)(h0 >> (8 * i)); mac[8 + i] = (uint8_t)(h1 >> (8 * i)); }
}
#endif
