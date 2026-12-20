// px_crypto.c - the Proxima layer over Monocypher and BLAKE3 (see px_crypto.h)
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "px_crypto.h"
#include "monocypher.h"
#include "optional/monocypher-ed25519.h"
#include "blake3.h"

#ifdef PX_CRYPTO_HOST
#include <sys/random.h>
int px_random(void* buf, size_t n) {
    uint8_t* p = (uint8_t*)buf;
    while (n) {
        ssize_t r = getrandom(p, n > 256 ? 256 : n, 0);
        if (r <= 0) return -1;
        p += r; n -= (size_t)r;
    }
    return 0;
}
#else
// Proxima system call 77 (SYS_GETRANDOM): buf, n (at most 256) -> n
static long px_getrandom(void* buf, long n) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(77L), "D"(buf), "S"(n) : "rcx", "r11", "memory");
    return ret;
}
int px_random(void* buf, size_t n) {
    uint8_t* p = (uint8_t*)buf;
    while (n) {
        long want = n > 256 ? 256 : (long)n;
        if (px_getrandom(p, want) != want) return -1;
        p += want; n -= (size_t)want;
    }
    return 0;
}
#endif

void px_wipe(void* p, size_t n) { crypto_wipe(p, n); }

int px_equal(const void* a, const void* b, size_t n) {
    const volatile uint8_t* x = (const volatile uint8_t*)a;
    const volatile uint8_t* y = (const volatile uint8_t*)b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(x[i] ^ y[i]);
    return (int)((1 & (((unsigned)d - 1) >> 8)) - 1);   // 0 if d == 0, else -1
}

// --- Hashing -------------------------------------------------------------------

void px_hash(uint8_t out[32], const void* data, size_t n) {
    blake3_hasher h;
    blake3_hasher_init(&h);
    blake3_hasher_update(&h, data, n);
    blake3_hasher_finalize(&h, out, 32);
}

void px_hash_keyed(uint8_t out[32], const uint8_t key[32], const void* data, size_t n) {
    blake3_hasher h;
    blake3_hasher_init_keyed(&h, key);
    blake3_hasher_update(&h, data, n);
    blake3_hasher_finalize(&h, out, 32);
    px_wipe(&h, sizeof h);
}

void px_kdf(uint8_t* out, size_t outlen, const char* context, const void* material, size_t n) {
    blake3_hasher h;
    blake3_hasher_init_derive_key(&h, context);
    blake3_hasher_update(&h, material, n);
    blake3_hasher_finalize(&h, out, outlen);
    px_wipe(&h, sizeof h);
}

// --- Encryption ------------------------------------------------------------------

void px_aead_seal(uint8_t* cipher, uint8_t mac[16], const uint8_t key[32], const uint8_t nonce[24],
                  const void* ad, size_t adlen, const void* plain, size_t n) {
    crypto_aead_lock(cipher, mac, key, nonce, (const uint8_t*)ad, adlen, (const uint8_t*)plain, n);
}

int px_aead_open(uint8_t* plain, const uint8_t mac[16], const uint8_t key[32], const uint8_t nonce[24],
                 const void* ad, size_t adlen, const void* cipher, size_t n) {
    return crypto_aead_unlock(plain, mac, key, nonce, (const uint8_t*)ad, adlen, (const uint8_t*)cipher, n);
}

int px_seal(uint8_t* out, const uint8_t key[32], const void* ad, size_t adlen, const void* plain, size_t n) {
    if (px_random(out, PX_AEAD_NONCE)) return -1;
    px_aead_seal(out + PX_SEAL_EXTRA, out + PX_AEAD_NONCE, key, out, ad, adlen, plain, n);
    return 0;
}

int px_unseal(uint8_t* plain, const uint8_t key[32], const void* ad, size_t adlen, const uint8_t* in, size_t inlen) {
    if (inlen < PX_SEAL_EXTRA) return -1;
    return px_aead_open(plain, in + PX_AEAD_NONCE, key, in, ad, adlen, in + PX_SEAL_EXTRA, inlen - PX_SEAL_EXTRA);
}

// --- Signatures --------------------------------------------------------------------

void px_sign_keypair(uint8_t secret[64], uint8_t pub[32], const uint8_t seed[32]) {
    uint8_t s[32];
    memcpy(s, seed, 32);                  // the call wipes its seed
    crypto_ed25519_key_pair(secret, pub, s);
}

int px_sign_new(uint8_t secret[64], uint8_t pub[32]) {
    uint8_t seed[32];
    if (px_random(seed, 32)) return -1;
    crypto_ed25519_key_pair(secret, pub, seed);
    return 0;
}

void px_sign(uint8_t sig[64], const uint8_t secret[64], const void* msg, size_t n) {
    crypto_ed25519_sign(sig, secret, (const uint8_t*)msg, n);
}

int px_verify(const uint8_t sig[64], const uint8_t pub[32], const void* msg, size_t n) {
    return crypto_ed25519_check(sig, pub, (const uint8_t*)msg, n);
}

// --- Key exchange ------------------------------------------------------------------

void px_x25519(uint8_t shared[32], const uint8_t secret[32], const uint8_t pub[32]) {
    crypto_x25519(shared, secret, pub);
}

void px_kx_public(uint8_t pub[32], const uint8_t secret[32]) { crypto_x25519_public_key(pub, secret); }

int px_kx_new(uint8_t secret[32], uint8_t pub[32]) {
    if (px_random(secret, 32)) return -1;
    crypto_x25519_public_key(pub, secret);
    return 0;
}

void px_kx(uint8_t key[32], const uint8_t my_secret[32], const uint8_t my_pub[32], const uint8_t their_pub[32]) {
    uint8_t m[96];
    crypto_x25519(m, my_secret, their_pub);
    // both sides put the public keys in the same order
    int mine_first = memcmp(my_pub, their_pub, 32) < 0;
    memcpy(m + 32, mine_first ? my_pub : their_pub, 32);
    memcpy(m + 64, mine_first ? their_pub : my_pub, 32);
    px_kdf(key, 32, "proxima 2026-12 x25519 key exchange", m, sizeof m);
    px_wipe(m, sizeof m);
}

// --- Passwords ------------------------------------------------------------------------

int px_argon2id(uint8_t* out, uint32_t outlen, const void* pass, uint32_t plen,
                const void* salt, uint32_t slen, const void* secret, uint32_t seclen,
                const void* ad, uint32_t adlen, uint32_t kib, uint32_t passes, uint32_t lanes) {
    if (!lanes || kib < 8 * lanes || !passes || slen < 8) return -1;
    void* work = malloc((size_t)kib * 1024);
    if (!work) return -1;
    crypto_argon2_config cfg = { CRYPTO_ARGON2_ID, kib, passes, lanes };
    crypto_argon2_inputs in = { (const uint8_t*)pass, (const uint8_t*)salt, plen, slen };
    crypto_argon2_extras ex = { (const uint8_t*)secret, (const uint8_t*)ad, seclen, adlen };
    crypto_argon2(out, outlen, work, cfg, in, ex);
    px_wipe(work, (size_t)kib * 1024);
    free(work);
    return 0;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_put(char* o, const uint8_t* p, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        o[k++] = B64[v >> 18 & 63];
        o[k++] = B64[v >> 12 & 63];
        if (i + 1 < n) o[k++] = B64[v >> 6 & 63];
        if (i + 2 < n) o[k++] = B64[v & 63];
    }
    return k;
}

static int b64_val(char c) {
    for (int i = 0; i < 64; i++) if (B64[i] == c) return i;
    return -1;
}

// Decode up to '$' or the end; bytes written, or -1
static long b64_get(uint8_t* out, size_t cap, const char* s, const char** end) {
    size_t n = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (; *s && *s != '$'; s++) {
        int v = b64_val(*s);
        if (v < 0) return -1;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) return -1;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    *end = s;
    return (long)n;
}

static size_t put_u(char* o, uint32_t v) {
    char t[12];
    int i = 0;
    do t[i++] = (char)('0' + v % 10); while (v /= 10);
    size_t k = 0;
    while (i) o[k++] = t[--i];
    return k;
}

static int get_u(const char** s, const char* key, uint32_t* v) {
    size_t kl = strlen(key);
    if (strncmp(*s, key, kl)) return -1;
    *s += kl;
    if (**s < '0' || **s > '9') return -1;
    uint64_t x = 0;
    while (**s >= '0' && **s <= '9') { x = x * 10 + (uint64_t)(**s - '0'); if (x > 0xFFFFFFFFu) return -1; (*s)++; }
    *v = (uint32_t)x;
    return 0;
}

int px_pwhash_params(char out[PX_PWHASH_STR], const char* password, size_t plen,
                     uint32_t kib, uint32_t passes, uint32_t lanes) {
    uint8_t salt[16], hash[32];
    if (px_random(salt, sizeof salt)) return -1;
    if (px_argon2id(hash, 32, password, (uint32_t)plen, salt, 16, 0, 0, 0, 0, kib, passes, lanes)) return -1;
    size_t k = 0;
    memcpy(out, "$argon2id$v=19$m=", 17); k = 17;
    k += put_u(out + k, kib);
    memcpy(out + k, ",t=", 3); k += 3;
    k += put_u(out + k, passes);
    memcpy(out + k, ",p=", 3); k += 3;
    k += put_u(out + k, lanes);
    out[k++] = '$';
    k += b64_put(out + k, salt, 16);
    out[k++] = '$';
    k += b64_put(out + k, hash, 32);
    out[k] = 0;
    px_wipe(hash, sizeof hash);
    return 0;
}

int px_pwhash(char out[PX_PWHASH_STR], const char* password, size_t plen) {
    return px_pwhash_params(out, password, plen, 19456, 2, 1);
}

int px_pwhash_verify(const char* s, const char* password, size_t plen) {
    uint32_t v, kib, passes, lanes;
    if (strncmp(s, "$argon2id$", 10)) return -1;
    s += 10;
    if (get_u(&s, "v=", &v) || v != 19 || *s++ != '$') return -1;
    if (get_u(&s, "m=", &kib) || *s++ != ',') return -1;
    if (get_u(&s, "t=", &passes) || *s++ != ',') return -1;
    if (get_u(&s, "p=", &lanes) || *s++ != '$') return -1;
    if (kib > (1u << 22) || passes > 64 || lanes > 64) return -1;   // at most 4 GiB of work area
    uint8_t salt[64], want[64], got[64];
    const char* e;
    long sl = b64_get(salt, sizeof salt, s, &e);
    if (sl < 8 || *e != '$') return -1;
    long hl = b64_get(want, sizeof want, e + 1, &e);
    if (hl < 16 || *e) return -1;
    if (px_argon2id(got, (uint32_t)hl, password, (uint32_t)plen, salt, (uint32_t)sl, 0, 0, 0, 0, kib, passes, lanes))
        return -1;
    int r = px_equal(got, want, (size_t)hl);
    px_wipe(got, sizeof got);
    return r;
}

// --- App identity and secrets (stage 44) --------------------------------------

#ifdef PX_CRYPTO_HOST
int px_app_info(px_appinfo_t* out) { (void)out; return -1; }
int px_app_key(uint8_t key[32], const char* context) { (void)key; (void)context; return -1; }
int px_secret_store(const char* name, const void* data, size_t n) { (void)name; (void)data; (void)n; return -1; }
long px_secret_load(const char* name, void* buf, size_t room) { (void)name; (void)buf; (void)room; return -1; }
#else
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static long px_sys3(long nr, long a, long b, long c) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return ret;
}

int px_app_info(px_appinfo_t* out) {
    return px_sys3(78, (long)out, 0, 0) == 0 ? 0 : -1;    // SYS_APP_INFO
}

int px_app_key(uint8_t key[32], const char* context) {
    size_t n = strlen(context);
    if (n > APP_KEY_CTX_MAX) return -1;
    return px_sys3(79, (long)context, (long)n, (long)key) == 0 ? 0 : -1;   // SYS_APP_KEY
}

static int secret_name_ok(const char* name) {
    size_t n = strlen(name);
    if (n == 0 || n > 40) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_')) return 0;
    }
    return name[0] != '.';
}

// The file and the key for one secret
static int secret_where(const char* name, char path[160], uint8_t key[32]) {
    if (!secret_name_ok(name)) return -1;
    px_appinfo_t in;
    if (px_app_info(&in) || !in.is_signed) return -1;
    char ctx[64];
    snprintf(ctx, sizeof ctx, "secret:%s", name);
    if (px_app_key(key, ctx)) return -1;
    snprintf(path, 160, "%s/SECRETS/%s.sec", in.home, name);
    return 0;
}

int px_secret_store(const char* name, const void* data, size_t n) {
    char path[160];
    uint8_t key[32];
    if (n > PX_SECRET_MAX || secret_where(name, path, key)) return -1;
    uint8_t* box = (uint8_t*)malloc(n + PX_SEAL_EXTRA);
    if (!box) { px_wipe(key, sizeof key); return -1; }
    // the name is bound in too: a sealed file renamed to another secret won't open
    int rc = px_seal(box, key, name, strlen(name), data, n);
    px_wipe(key, sizeof key);
    if (!rc) {
        char dir[160];
        snprintf(dir, sizeof dir, "%s", path);
        *strrchr(dir, '/') = 0;
        char* home_end = strrchr(dir, '/');
        *home_end = 0;
        mkdir(dir, 0700);                 // its folder (a system tool's is made here)
        *home_end = '/';
        mkdir(dir, 0700);                 // SECRETS
        FILE* f = fopen(path, "wb");
        rc = -1;
        if (f) {
            if (fwrite(box, 1, n + PX_SEAL_EXTRA, f) == n + PX_SEAL_EXTRA && fflush(f) == 0 &&
                fsync(fileno(f)) == 0) rc = 0;
            if (fclose(f)) rc = -1;
        }
    }
    free(box);
    return rc;
}

long px_secret_load(const char* name, void* buf, size_t room) {
    char path[160];
    uint8_t key[32];
    if (secret_where(name, path, key)) return -1;
    long got = -1;
    uint8_t* box = (uint8_t*)malloc(PX_SECRET_MAX + PX_SEAL_EXTRA);
    FILE* f = fopen(path, "rb");
    if (box && f) {
        size_t n = fread(box, 1, PX_SECRET_MAX + PX_SEAL_EXTRA, f);
        if (n >= PX_SEAL_EXTRA && n - PX_SEAL_EXTRA <= room &&
            px_unseal((uint8_t*)buf, key, name, strlen(name), box, n) == 0)
            got = (long)(n - PX_SEAL_EXTRA);
    }
    if (f) fclose(f);
    free(box);
    px_wipe(key, sizeof key);
    return got;
}
#endif
