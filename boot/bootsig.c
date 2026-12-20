// bootsig.c - the bootloader's half of verified boot (stage 45, Boot Hop).
//
// kernel.elf ends with the same signature block as every program
// (abi/appsig.h), signed with the build's key as app "proxima.kernel".
// The bootloader checks it before it loads a single segment: a kernel that
// was changed in any byte, or signed by another key, does not boot (and the
// Limine fallback is not tried either, since that would boot it anyway).
// Monocypher (third_party/monocypher, unchanged) does the BLAKE2b and Ed25519.
#include <stdint.h>
#include <stddef.h>
#include "monocypher.h"
#include "optional/monocypher-ed25519.h"
#include "appsig.h"
#define PX_KEYS_ATTR            /* the bootloader is a PE file: no ELF section names */
#include "px_keys.h"

// The compiler may call these (no C library here)
void* memcpy(void* d, const void* s, size_t n) {
    uint8_t* a = (uint8_t*)d;
    const uint8_t* b = (const uint8_t*)s;
    while (n--) *a++ = *b++;
    return d;
}
void* memmove(void* d, const void* s, size_t n) {
    uint8_t* a = (uint8_t*)d;
    const uint8_t* b = (const uint8_t*)s;
    if (a < b) { while (n--) *a++ = *b++; }
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void* memset(void* d, int c, size_t n) {
    uint8_t* a = (uint8_t*)d;
    while (n--) *a++ = (uint8_t)c;
    return d;
}
int memcmp(const void* x, const void* y, size_t n) {
    const uint8_t* a = (const uint8_t*)x;
    const uint8_t* b = (const uint8_t*)y;
    for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
    return 0;
}

static int same(const void* x, const void* y, size_t n) { return memcmp(x, y, n) == 0; }

// 0: good, the kernel's length without the block in *body and the signer's
// public key in key[32]. -1 no block. -2 a block that doesn't check out.
int bl_verify_kernel(const uint8_t* buf, uint64_t size, uint64_t* body, uint8_t key[32]) {
    if (size < PXSIG_SIZE + 64) return -1;
    const pxsig_t* s = (const pxsig_t*)(buf + size - PXSIG_SIZE);
    if (!same(s->magic, PXSIG_MAGIC, 8)) return -1;
    if (s->version != 1 || s->size != PXSIG_SIZE || s->body_len != size - PXSIG_SIZE || s->flags)
        return -2;
    static const char kid[] = "proxima.kernel";
    if (!same(s->id, kid, sizeof kid)) return -2;
    int trusted = 0;
    for (int i = 0; i < PX_TRUSTED_N; i++) if (!crypto_verify32(s->key, px_trusted_keys[i])) trusted = 1;
    if (!trusted) return -2;
    uint8_t d[64];
    crypto_blake2b(d, 64, buf, (size_t)s->body_len);
    if (crypto_verify64(d, s->digest)) return -2;
    if (crypto_ed25519_check(s->sig, s->key, (const uint8_t*)s, PXSIG_SIGNED)) return -2;
    *body = s->body_len;
    memcpy(key, s->key, 32);
    return 0;
}
