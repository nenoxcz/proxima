// Fast Hop (stage 56): ChaCha20 with vector registers (crypto/chacha_fast.c,
// crypto/chacha_simd.c). The same bytes as Monocypher's, which it checks
// itself against on first use (and falls back to if they ever differ).
#ifndef PROXIMA_CHACHA_FAST_H
#define PROXIMA_CHACHA_FAST_H
#include <stdint.h>
#include <stddef.h>

// crypto_chacha20_djb and crypto_chacha20_x, faster: the next counter
uint64_t px_chacha20_djb(uint8_t* out, const uint8_t* in, size_t len,
                         const uint8_t key[32], const uint8_t nonce[8], uint64_t ctr);
uint64_t px_chacha20_x(uint8_t* out, const uint8_t* in, size_t len,
                       const uint8_t key[32], const uint8_t nonce[24], uint64_t ctr);

void px_chacha_ready(void);    // stage 61: pick SSE2 / AVX2 now (before cores share a job)

// chacha_simd.c: only between sched_simd_begin and sched_simd_end
void chacha_sse2(const uint32_t k[8], uint64_t ctr, const uint32_t n[2],
                 const uint8_t* in, uint8_t* out, size_t groups);   // 256 bytes a group
void chacha_avx2(const uint32_t k[8], uint64_t ctr, const uint32_t n[2],
                 const uint8_t* in, uint8_t* out, size_t groups);   // 512 bytes a group
void chacha_simd_clear(void);

// sched.c: vector registers for the kernel, on this core, interrupts off
// (the program's vector state saved first); end: the program's state comes
// back on its next vector instruction
uint64_t sched_simd_begin(void);
void sched_simd_end(uint64_t flags);
#endif
