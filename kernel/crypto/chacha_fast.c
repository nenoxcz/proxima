// chacha_fast.c - Fast Hop (stage 56): ChaCha20 for the home folder
// encryption (fs/fcrypt.c), with vector registers.
//
// Monocypher's ChaCha20 does one 64-byte block at a time in plain C (about
// 80 MB/s under QEMU). This runs 4 blocks side by side in SSE2 registers (every
// x86-64 has them), or 8 in AVX2 ones when the CPU and XCR0 allow, in pieces
// of 16 KB: each piece with interrupts off, after the program's vector state
// is saved away (sched_simd_begin), and with the key stream cleared out of the
// registers after it. What is left over (under 256 or 512 bytes) goes through
// Monocypher. The first time it runs it checks itself against Monocypher on
// a few blocks that cross a counter wrap (if they ever differ, it says so on
// the serial line and Monocypher does everything from then on), and when
// both SSE2 and AVX2 work it times them and keeps the faster.
#include <stdint.h>
#include <stddef.h>
#include "kstring.h"
#include "px_cold.h"
#include "serial.h"
#include "cpu.h"
#include "mm.h"
#include "chacha_fast.h"
#include "../../third_party/monocypher/monocypher.h"

#define PIECE 16384             // bytes a turn with interrupts off


PX_BSS_LATE4 static int cf_state;   // 0 not checked, 1 SSE2, 2 AVX2, -1 Monocypher only

PX_COLD static int use_avx2(void) { return cpu_has(CPUF_AVX2) && (fpu_xcr0 & 6) == 6; }

PX_LATE3 static uint64_t run_late(uint8_t* out, const uint8_t* in, size_t len,
                                  const uint8_t key[32], const uint8_t nonce[8], uint64_t ctr, int avx);
// stage 65: the body is run_late (.pxl_text3); this stub keeps the old size here
PX_COLD static uint64_t run(uint8_t* out, const uint8_t* in, size_t len,
                            const uint8_t key[32], const uint8_t nonce[8], uint64_t ctr, int avx) {
    PX_FILL(377);
    return run_late(out, in, len, key, nonce, ctr, avx);
}

// Against Monocypher: 1100 bytes (whole groups, then a tail) from a counter
// that wraps its low word inside the first group
PX_COLD static int self_check(int avx) {
    static uint8_t a[1100] PX_BSS_LATE4, b[1100] PX_BSS_LATE4;
    uint8_t key[32], nonce[8];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)(i * 7 + 1);
    for (int i = 0; i < 8; i++) nonce[i] = (uint8_t)(0xA0 + i);
    for (int i = 0; i < 1100; i++) a[i] = b[i] = (uint8_t)(i * 13);
    uint64_t ctr = 0x00000001FFFFFFFDull;
    uint64_t c1 = run(a, a, sizeof a, key, nonce, ctr, avx);
    uint64_t c2 = crypto_chacha20_djb(b, b, sizeof b, key, nonce, ctr);
    int ok = c1 == c2;
    for (int i = 0; i < 1100; i++) ok &= a[i] == b[i];
    return ok;
}

PX_COLD static uint64_t tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

// Cycles for 16 KB, best of three
PX_COLD static uint64_t time_it(uint8_t* b, int avx) {
    uint8_t key[32], nonce[8];                  // set here: an initializer would sit in .rodata
    memset(key, 0x11, sizeof key);
    memset(nonce, 0x22, sizeof nonce);
    uint64_t best = ~0ull;
    for (int i = 0; i < 3; i++) {
        uint64_t t0 = tsc();
        run(b, b, 16384, key, nonce, 0, avx);
        uint64_t t = tsc() - t0;
        if (t < best) best = t;
    }
    return best;
}

// The first use: check both against Monocypher, then keep the faster. On
// real CPUs AVX2 does twice the work of SSE2 (host: 1.8 against 1.0 GB/s);
// under QEMU's emulation AVX2 came out slower (157 against 197 MB/s), so it
// is measured, not assumed.
PX_COLD static int choose(void) {
    if (!self_check(0)) return -1;
    if (!use_avx2() || !self_check(1)) return 1;
    uint8_t* b = (uint8_t*)kmalloc(16384);
    if (!b) return 1;
    memset(b, 0, 16384);
    uint64_t s = time_it(b, 0), a = time_it(b, 1);
    kfree(b);
    return a < s ? 2 : 1;
}

// Stage 61: the choice made now, before other cores share a job (the self
// check and the timing use buffers of their own, one core at a time)
PX_LATE void px_chacha_ready(void) {
    uint8_t k[32], n[8], b[64];
    memset(k, 0, sizeof k); memset(n, 0, sizeof n); memset(b, 0, sizeof b);
    if (!__atomic_load_n(&cf_state, __ATOMIC_ACQUIRE)) px_chacha20_djb(b, b, sizeof b, k, n, 0);
}

PX_COLD uint64_t px_chacha20_djb(uint8_t* out, const uint8_t* in, size_t len,
                                 const uint8_t key[32], const uint8_t nonce[8], uint64_t ctr) {
    int st = __atomic_load_n(&cf_state, __ATOMIC_ACQUIRE);
    if (!st) {
        st = choose();
        __atomic_store_n(&cf_state, st, __ATOMIC_RELEASE);
        write_serial(st == 2 ? PX_STR("[CRYPT] ChaCha20 with AVX2 (8 blocks at once)\n")
                   : st == 1 ? (use_avx2() ? PX_STR("[CRYPT] ChaCha20 with SSE2 (4 blocks at once; faster than AVX2 here)\n")
                                           : PX_STR("[CRYPT] ChaCha20 with SSE2 (4 blocks at once)\n"))
                   : PX_STR("[CRYPT] vector ChaCha20 does not match: plain C from now on\n"));
    }
    if (st < 0 || !in || !out) return crypto_chacha20_djb(out, in, len, key, nonce, ctr);
    return run(out, in, len, key, nonce, ctr, st == 2);
}

PX_COLD uint64_t px_chacha20_x(uint8_t* out, const uint8_t* in, size_t len,
                               const uint8_t key[32], const uint8_t nonce[24], uint64_t ctr) {
    uint8_t sub[32];
    crypto_chacha20_h(sub, key, nonce);
    ctr = px_chacha20_djb(out, in, len, sub, nonce + 16, ctr);
    crypto_wipe(sub, sizeof sub);
    return ctr;
}

// Stage 65: the vector code keeps registers on the stack with aligned
// moves, and core 0's idle loop (which now writes sealed files: the homes'
// record and maps are system files) runs on a stack that is not 16-byte
// aligned. There it goes through fat32.c's bh_acall, which aligns it.
PX_LATE3 static uint64_t run_body(uint8_t* out, const uint8_t* in, size_t len,
                                  const uint8_t key[32], const uint8_t nonce[8], uint64_t ctr, int avx) {
    size_t unit = avx ? 512 : 256;
    if (len >= unit) {
        uint32_t k[8], n[2];
        memcpy(k, key, 32);
        memcpy(n, nonce, 8);
        while (len >= unit) {
            size_t g = len / unit;
            if (g > PIECE / unit) g = PIECE / unit;
            uint64_t fl = sched_simd_begin();
            if (avx) chacha_avx2(k, ctr, n, in, out, g);
            else { chacha_sse2(k, ctr, n, in, out, g); chacha_simd_clear(); }
            sched_simd_end(fl);
            size_t done = g * unit;
            in += done;
            out += done;
            len -= done;
            ctr += done / 64;
        }
        crypto_wipe(k, sizeof k);
    }
    if (len) ctr = crypto_chacha20_djb(out, in, len, key, nonce, ctr);
    return ctr;
}

typedef struct {
    uint8_t* out; const uint8_t* in; size_t len;
    const uint8_t* key; const uint8_t* nonce; uint64_t ctr; int avx;
} run_args_t;
void bh_acall(void (*fn)(void*), void* arg);
PX_LATE3 static void run_thunk(void* x) {
    run_args_t* a = (run_args_t*)x;
    a->ctr = run_body(a->out, a->in, a->len, a->key, a->nonce, a->ctr, a->avx);
}
PX_LATE3 static uint64_t run_late(uint8_t* out, const uint8_t* in, size_t len,
                                  const uint8_t key[32], const uint8_t nonce[8], uint64_t ctr, int avx) {
    if (__builtin_expect(((uintptr_t)__builtin_frame_address(0) & 15) == 0, 1))
        return run_body(out, in, len, key, nonce, ctr, avx);
    run_args_t a = { out, in, len, key, nonce, ctr, avx };
    bh_acall(run_thunk, &a);
    return a.ctr;
}
