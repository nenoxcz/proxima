// ccrypt.c - libpxcrypto inside Proxima: the same published test vectors as
// the host's tests/crypto_test.c, random bytes from the kernel, and speeds.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define main crypto_vectors
#include "crypto_test.c"
#undef main

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int main(void) {
    int bad = crypto_vectors();
    // random bytes: getentropy (the kernel) and px_random agree in kind
    uint8_t a[64], b[64];
    int ok = getentropy(a, sizeof a) == 0 && px_random(b, sizeof b) == 0 && memcmp(a, b, sizeof a);
    int zeros = 0;
    for (int i = 0; i < 64; i++) zeros += !a[i];
    printf("CRYPT random %s (zero bytes %d of 64)\n", ok && zeros < 8 ? "ok" : "FAIL", zeros);
    if (!ok) bad = 1;

    static uint8_t buf[1 << 20], out[(1 << 20) + 64];
    uint8_t h[32], key[32], sk[64], pk[32], sig[64], x1[32], x2[32];
    px_random(buf, 4096);
    px_random(key, 32);
    double t = now_ms();
    for (int i = 0; i < 4; i++) px_hash(h, buf, sizeof buf);
    printf("CRYPT blake3 %.0f MB/s\n", 4.0 / ((now_ms() - t) / 1e3));
    t = now_ms();
    for (int i = 0; i < 2; i++) px_sha256(h, buf, sizeof buf);
    printf("CRYPT sha256 %.0f MB/s\n", 2.0 / ((now_ms() - t) / 1e3));
    t = now_ms();
    for (int i = 0; i < 2; i++) px_seal(out, key, 0, 0, buf, sizeof buf);
    printf("CRYPT xchacha20-poly1305 %.0f MB/s\n", 2.0 / ((now_ms() - t) / 1e3));
    px_sign_new(sk, pk);
    t = now_ms();
    for (int i = 0; i < 50; i++) px_sign(sig, sk, buf, 64);
    printf("CRYPT ed25519 sign %.0f us\n", (now_ms() - t) * 1e3 / 50);
    t = now_ms();
    for (int i = 0; i < 50; i++) if (px_verify(sig, pk, buf, 64)) bad = 1;
    printf("CRYPT ed25519 verify %.0f us\n", (now_ms() - t) * 1e3 / 50);
    t = now_ms();
    for (int i = 0; i < 50; i++) px_x25519(x1, key, pk);
    printf("CRYPT x25519 %.0f us\n", (now_ms() - t) * 1e3 / 50);
    char pw[PX_PWHASH_STR];
    t = now_ms();
    int r = px_pwhash(pw, "correct horse", 13);
    double tp = now_ms() - t;
    int v = px_pwhash_verify(pw, "correct horse", 13);
    printf("CRYPT argon2id 19 MiB t=2 %.0f ms %s\n", tp, (!r && !v) ? "ok" : "FAIL");
    if (r || v) bad = 1;
    (void)x2;
    printf("CRYPT done, failures %d\n", bad ? 1 : 0);
    return bad;
}
