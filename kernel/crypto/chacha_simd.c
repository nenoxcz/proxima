// chacha_simd.c - Fast Hop (stage 56): ChaCha20 (djb: 64-bit counter,
// 64-bit nonce) on 4 blocks at once with SSE2, or 8 with AVX2.
//
// The only kernel file built with vector registers allowed (the Makefile
// drops -mgeneral-regs-only for it). Its functions run only between
// sched_simd_begin and sched_simd_end (sched.c, called by chacha_fast.c):
// interrupts off, the program's vector state saved away, so nothing here
// can clobber it. Nothing else may call them.
//
// Each lane of a vector is one block: the 16 state words of 4 (or 8)
// consecutive blocks side by side, the counter one higher in each lane. After
// the 20 rounds the lanes are turned back into blocks (a 4x4 transpose) and
// xored with the input.
#include <stdint.h>
#include <stddef.h>
#include "px_cold.h"
#include "chacha_fast.h"

typedef uint32_t v4u __attribute__((vector_size(16)));
typedef uint32_t v8u __attribute__((vector_size(32)));
typedef uint32_t v4u_un __attribute__((vector_size(16), aligned(1)));
typedef uint32_t v8u_un __attribute__((vector_size(32), aligned(1)));

// Every constant is built at run time from a scalar the compiler can't see
// through (OPQ): a vector constant would go to the constant pool in .rodata,
// and the kernel's .rodata stays where it is (layout.order)
#define OPQ(v) ({ uint32_t o_ = (v); __asm__("" : "+r"(o_)); o_; })

// Rotations by constant counts. The SSE2 code gets them from plain C
// (shifts and, for 16, word shuffles, all with immediates: no constant pool,
// and QEMU turns immediate vector shifts into host vector code; shifts by a
// count in a register were 4x slower there). The AVX2 code spells its shifts
// out (ROTA): left to itself the compiler turns 8 and 16 into byte shuffles
// whose masks sit in the constant pool.
#define ROTL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define ROTA(x, n) ({ v8u l_, r_;                                              \
        __asm__("vpslld %2, %1, %0" : "=x"(l_) : "x"(x), "i"(n));             \
        __asm__("vpsrld %2, %1, %0" : "=x"(r_) : "x"(x), "i"(32 - (n)));      \
        l_ | r_; })

#define QRX(R, a, b, c, d)                       \
    a += b; d ^= a; d = R(d, 16);         \
    c += d; b ^= c; b = R(b, 12);         \
    a += b; d ^= a; d = R(d, 8);          \
    c += d; b ^= c; b = R(b, 7);

#define ROUNDS(R, x)                                                    \
    for (int r = 0; r < 10; r++) {                                   \
        QRX(R, x[0], x[4], x[8],  x[12]); QRX(R, x[1], x[5], x[9],  x[13]);  \
        QRX(R, x[2], x[6], x[10], x[14]); QRX(R, x[3], x[7], x[11], x[15]);  \
        QRX(R, x[0], x[5], x[10], x[15]); QRX(R, x[1], x[6], x[11], x[12]);  \
        QRX(R, x[2], x[7], x[8],  x[13]); QRX(R, x[3], x[4], x[9],  x[14]);  \
    }

// 4 blocks: groups of 256 bytes
PX_SIDE void chacha_sse2(const uint32_t k[8], uint64_t ctr, const uint32_t n[2],
                         const uint8_t* in, uint8_t* out, size_t groups) {
    const uint32_t c0 = OPQ(0x61707865u), c1 = OPQ(0x3320646eu), c2 = OPQ(0x79622d32u), c3 = OPQ(0x6b206574u);
    for (; groups; groups--, ctr += 4, in += 256, out += 256) {
        v4u s[16], x[16];
        s[0] = (v4u){ 0, 0, 0, 0 } + c0;
        s[1] = (v4u){ 0, 0, 0, 0 } + c1;
        s[2] = (v4u){ 0, 0, 0, 0 } + c2;
        s[3] = (v4u){ 0, 0, 0, 0 } + c3;
        for (int i = 0; i < 8; i++) s[4 + i] = (v4u){ 0, 0, 0, 0 } + k[i];
        uint64_t q0 = ctr, q1 = ctr + OPQ(1), q2 = ctr + OPQ(2), q3 = ctr + OPQ(3);   // the lanes' counters
        s[12] = (v4u){ (uint32_t)q0, (uint32_t)q1, (uint32_t)q2, (uint32_t)q3 };
        s[13] = (v4u){ (uint32_t)(q0 >> 32), (uint32_t)(q1 >> 32), (uint32_t)(q2 >> 32), (uint32_t)(q3 >> 32) };
        s[14] = (v4u){ 0, 0, 0, 0 } + n[0];
        s[15] = (v4u){ 0, 0, 0, 0 } + n[1];
        for (int i = 0; i < 16; i++) x[i] = s[i];
        ROUNDS(ROTL, x)
        for (int i = 0; i < 16; i++) x[i] += s[i];
        for (int g = 0; g < 4; g++) {          // words 4g .. 4g+3 of each block
            v4u a = x[4 * g], b = x[4 * g + 1], c = x[4 * g + 2], d = x[4 * g + 3];
            v4u t0 = __builtin_shufflevector(a, b, 0, 4, 1, 5);
            v4u t1 = __builtin_shufflevector(a, b, 2, 6, 3, 7);
            v4u t2 = __builtin_shufflevector(c, d, 0, 4, 1, 5);
            v4u t3 = __builtin_shufflevector(c, d, 2, 6, 3, 7);
            v4u r[4] = {
                __builtin_shufflevector(t0, t2, 0, 1, 4, 5),
                __builtin_shufflevector(t0, t2, 2, 3, 6, 7),
                __builtin_shufflevector(t1, t3, 0, 1, 4, 5),
                __builtin_shufflevector(t1, t3, 2, 3, 6, 7),
            };
            for (int j = 0; j < 4; j++) {
                size_t o = (size_t)j * 64 + (size_t)g * 16;
                *(v4u_un*)(out + o) = *(const v4u_un*)(in + o) ^ r[j];
            }
        }
    }
}

// 8 blocks: groups of 512 bytes
__attribute__((target("avx2")))
PX_SIDE void chacha_avx2(const uint32_t k[8], uint64_t ctr, const uint32_t n[2],
                         const uint8_t* in, uint8_t* out, size_t groups) {
    const uint32_t c0 = OPQ(0x61707865u), c1 = OPQ(0x3320646eu), c2 = OPQ(0x79622d32u), c3 = OPQ(0x6b206574u);
    const v8u z = { 0, 0, 0, 0, 0, 0, 0, 0 };
    for (; groups; groups--, ctr += 8, in += 512, out += 512) {
        v8u s[16], x[16];
        s[0] = z + c0;
        s[1] = z + c1;
        s[2] = z + c2;
        s[3] = z + c3;
        for (int i = 0; i < 8; i++) s[4 + i] = z + k[i];
        uint32_t ql[8], qh[8];
        uint64_t q = ctr, inc = OPQ(1);
        for (int i = 0; i < 8; i++, q += inc) { ql[i] = (uint32_t)q; qh[i] = (uint32_t)(q >> 32); __asm__("" : "+r"(q)); }
        s[12] = (v8u){ ql[0], ql[1], ql[2], ql[3], ql[4], ql[5], ql[6], ql[7] };
        s[13] = (v8u){ qh[0], qh[1], qh[2], qh[3], qh[4], qh[5], qh[6], qh[7] };
        s[14] = z + n[0];
        s[15] = z + n[1];
        for (int i = 0; i < 16; i++) x[i] = s[i];
        ROUNDS(ROTA, x)
        for (int i = 0; i < 16; i++) x[i] += s[i];
        for (int g = 0; g < 4; g++) {
            v8u a = x[4 * g], b = x[4 * g + 1], c = x[4 * g + 2], d = x[4 * g + 3];
            // the same 4x4 transpose in each 128-bit half: blocks 0-3 below, 4-7 above
            v8u t0 = __builtin_shufflevector(a, b, 0, 8, 1, 9, 4, 12, 5, 13);
            v8u t1 = __builtin_shufflevector(a, b, 2, 10, 3, 11, 6, 14, 7, 15);
            v8u t2 = __builtin_shufflevector(c, d, 0, 8, 1, 9, 4, 12, 5, 13);
            v8u t3 = __builtin_shufflevector(c, d, 2, 10, 3, 11, 6, 14, 7, 15);
            v8u r[4] = {
                __builtin_shufflevector(t0, t2, 0, 1, 8, 9, 4, 5, 12, 13),
                __builtin_shufflevector(t0, t2, 2, 3, 10, 11, 6, 7, 14, 15),
                __builtin_shufflevector(t1, t3, 0, 1, 8, 9, 4, 5, 12, 13),
                __builtin_shufflevector(t1, t3, 2, 3, 10, 11, 6, 7, 14, 15),
            };
            for (int j = 0; j < 4; j++) {
                v4u lo4 = __builtin_shufflevector(r[j], r[j], 0, 1, 2, 3);
                v4u hi4 = __builtin_shufflevector(r[j], r[j], 4, 5, 6, 7);
                size_t o = (size_t)j * 64 + (size_t)g * 16;
                *(v4u_un*)(out + o) = *(const v4u_un*)(in + o) ^ lo4;
                *(v4u_un*)(out + 256 + o) = *(const v4u_un*)(in + 256 + o) ^ hi4;
            }
        }
    }
    __asm__ volatile("vzeroall" ::: "memory");   // no key stream left in the registers
}

// What is left in the vector registers is key stream: cleared before the
// program's own state comes back (sched_simd_end sets CR0.TS, so that state is
// loaded fresh on its next use anyway; this keeps key stream from lingering in
// between). The AVX2 path clears its own (vzeroall).
PX_SIDE void chacha_simd_clear(void) {
    __asm__ volatile("pxor %%xmm0, %%xmm0\n pxor %%xmm1, %%xmm1\n pxor %%xmm2, %%xmm2\n pxor %%xmm3, %%xmm3\n"
                     "pxor %%xmm4, %%xmm4\n pxor %%xmm5, %%xmm5\n pxor %%xmm6, %%xmm6\n pxor %%xmm7, %%xmm7\n"
                     "pxor %%xmm8, %%xmm8\n pxor %%xmm9, %%xmm9\n pxor %%xmm10, %%xmm10\n pxor %%xmm11, %%xmm11\n"
                     "pxor %%xmm12, %%xmm12\n pxor %%xmm13, %%xmm13\n pxor %%xmm14, %%xmm14\n pxor %%xmm15, %%xmm15\n"
                     ::: "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
                         "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "memory");
}
