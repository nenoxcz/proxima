// random.c - Stage 41: the kernel's random numbers.
//
// ChaCha20 (the block function of RFC 8439, written here from the RFC) run
// as a "fast key erasure" generator: each request makes fresh blocks from
// the key, the first 32 bytes become the next key and the rest are handed
// out, so a key read from memory later cannot rebuild earlier output.
//
// Seed: RDSEED, else RDRAND, where the CPU has them (32 words), mixed with
// TSC jitter of timed loops and the time of day. Every request also stirs
// in the TSC. Without RDRAND/RDSEED (QEMU's default qemu64 model) the seed
// is only timing jitter: good enough to make addresses and canaries differ
// from boot to boot, not a source for long-lived keys. The boot line says
// which one it got.
//
// Used for AT_RANDOM (a program's stack canary and its C library's seed),
// address randomization and the kernel's own stack canary. Rare calls, so
// all of it is PX_COLD (px_cold.h).
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "serial.h"
#include "spinlock.h"
#include "px_cold.h"
#include "random.h"

PX_BSS_LATE static uint32_t rkey[8];
PX_BSS_LATE static uint64_t rctr;
PX_BSS_LATE static spinlock_t rlock;
PX_BSS_LATE int random_hw;            // 2 RDSEED, 1 RDRAND, 0 timing only

#define ROTL(v, n) (((v) << (n)) | ((v) >> (32 - (n))))
#define QR(a, b, c, d) \
    a += b; d ^= a; d = ROTL(d, 16); c += d; b ^= c; b = ROTL(b, 12); \
    a += b; d ^= a; d = ROTL(d, 8);  c += d; b ^= c; b = ROTL(b, 7)

// One 64-byte ChaCha20 block: key, 64-bit counter, 64-bit nonce
PX_COLD static void chacha_block(const uint32_t key[8], uint64_t ctr, uint64_t nonce, uint32_t out[16]) {
    uint32_t s[16] = {
        0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,   // "expand 32-byte k"
        key[0], key[1], key[2], key[3], key[4], key[5], key[6], key[7],
        (uint32_t)ctr, (uint32_t)(ctr >> 32), (uint32_t)nonce, (uint32_t)(nonce >> 32),
    };
    uint32_t x[16];
    for (int i = 0; i < 16; i++) x[i] = s[i];
    for (int i = 0; i < 10; i++) {            // 20 rounds
        QR(x[0], x[4], x[8],  x[12]); QR(x[1], x[5], x[9],  x[13]);
        QR(x[2], x[6], x[10], x[14]); QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]); QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8],  x[13]); QR(x[3], x[4], x[9],  x[14]);
    }
    for (int i = 0; i < 16; i++) out[i] = x[i] + s[i];
}

static inline uint64_t rnd_tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

// One word from the CPU's generator; 0 when it has none or keeps failing
PX_COLD static int hw_word(uint64_t* v) {
    for (int t = 0; t < 16; t++) {
        unsigned char ok;
        if (random_hw == 2)
            __asm__ volatile("rdseed %0; setc %1" : "=r"(*v), "=qm"(ok));
        else if (random_hw == 1)
            __asm__ volatile("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
        else
            return 0;
        if (ok) return 1;
        __asm__ volatile("pause");
    }
    return 0;
}

PX_COLD void random_init(void) {
    uint32_t r[4];
    cpuid(1, 0, r);
    if (r[2] & (1u << 30)) random_hw = 1;          // RDRAND
    cpuid(0, 0, r);
    if (r[0] >= 7) {
        cpuid(7, 0, r);
        if (r[1] & (1u << 18)) random_hw = 2;      // RDSEED
    }
    // 32 words of seed: the CPU's generator where it works, always XORed
    // with the TSC jitter of loops whose length depends on the last sample
    uint32_t e[32];
    uint64_t prev = rnd_tsc();
    for (int i = 0; i < 32; i++) {
        uint64_t hw = 0;
        if (!hw_word(&hw) && random_hw == 2) {     // RDSEED ran dry: RDRAND
            random_hw = 1;
            hw_word(&hw);
        }
        volatile uint32_t spin = 64 + (uint32_t)(prev & 255);
        while (spin--) __asm__ volatile("" ::: "memory");
        uint64_t now = rnd_tsc();
        e[i] = (uint32_t)(hw ^ (hw >> 32)) ^ (uint32_t)(now - prev) ^ (uint32_t)(now >> 7);
        prev = now;
    }
    // Squeeze 32 words into the key through ChaCha itself
    uint32_t out[16];
    chacha_block(&e[0], 0, ((uint64_t)e[16] << 32) | e[17], out);
    for (int i = 0; i < 8; i++) rkey[i] = out[i] ^ e[8 + i];
    chacha_block(rkey, 1, ((uint64_t)e[24] << 32) | e[25], out);
    for (int i = 0; i < 8; i++) rkey[i] ^= out[8 + i] ^ e[18 + i];
    rctr = 2;
    for (int i = 0; i < 32; i++) e[i] = 0;
    for (int i = 0; i < 16; i++) out[i] = 0;
    write_serial(PX_STR("[Random] ChaCha20 seeded from "));
    write_serial(random_hw == 2 ? PX_STR("RDSEED") : random_hw == 1 ? PX_STR("RDRAND")
                                : PX_STR("timing only (no RDRAND)"));
    write_serial(PX_STR("\n"));
}

PX_COLD void random_bytes(void* buf, size_t n) {
    uint8_t* p = (uint8_t*)buf;
    uint64_t fl = spin_lock_irqsave(&rlock);
    uint64_t stir = rnd_tsc();
    uint64_t hw;
    if (hw_word(&hw)) stir ^= hw;
    uint32_t out[16];
    // New key first, then the output blocks: an earlier key is never kept
    chacha_block(rkey, rctr++, stir, out);
    for (int i = 0; i < 8; i++) rkey[i] = out[i];
    while (n) {
        chacha_block(rkey, rctr++, stir, out);
        size_t k = n < 64 ? n : 64;
        const uint8_t* o = (const uint8_t*)out;
        for (size_t i = 0; i < k; i++) p[i] = o[i];
        p += k;
        n -= k;
    }
    chacha_block(rkey, rctr++, stir, out);       // and a fresh key after them
    for (int i = 0; i < 8; i++) rkey[i] = out[i];
    for (int i = 0; i < 16; i++) out[i] = 0;
    spin_unlock_irqrestore(&rlock, fl);
}

PX_COLD uint64_t random_u64(void) {
    uint64_t v;
    random_bytes(&v, sizeof v);
    return v;
}
