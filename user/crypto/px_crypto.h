// px_crypto.h - Proxima's crypto library (libpxcrypto, stage 43).
//
// Vetted algorithms only, from vetted code: Monocypher 4.0.3 (XChaCha20-
// Poly1305, X25519, Ed25519, Argon2id) and the official BLAKE3 C code, plus
// Proxima's own SHA-256. This file is the Proxima layer on top: one obvious
// way to do each job, keys and nonces handled for the caller, secrets wiped,
// comparisons in constant time. It wraps those libraries; it never replaces
// an algorithm with a home-made one.
#ifndef PX_CRYPTO_H
#define PX_CRYPTO_H
#include <stdint.h>
#include <stddef.h>

// Random bytes from the kernel (ChaCha20 seeded from RDSEED/RDRAND).
// 0, or -1 if the kernel could not give them.
int px_random(void* buf, size_t n);

// Secrets: wipe so the compiler can't skip it; compare in constant time
// (0 when equal, -1 when not)
void px_wipe(void* p, size_t n);
int px_equal(const void* a, const void* b, size_t n);

// Hashing. BLAKE3 for everything new; SHA-256 where a format asks for it.
void px_hash(uint8_t out[32], const void* data, size_t n);                              // BLAKE3
void px_hash_keyed(uint8_t out[32], const uint8_t key[32], const void* data, size_t n);  // BLAKE3 MAC
// A key for one purpose from key material. context names the purpose and
// should be a fixed string like "proxima secret-store v1 item key".
void px_kdf(uint8_t* out, size_t outlen, const char* context, const void* material, size_t n);

typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; uint32_t used; } px_sha256_ctx;
void px_sha256_init(px_sha256_ctx* c);
void px_sha256_update(px_sha256_ctx* c, const void* data, size_t n);
void px_sha256_final(px_sha256_ctx* c, uint8_t out[32]);
void px_sha256(uint8_t out[32], const void* data, size_t n);
void px_hmac_sha256(uint8_t out[32], const void* key, size_t klen, const void* data, size_t n);

// Authenticated encryption, XChaCha20-Poly1305 (libsodium's
// crypto_aead_xchacha20poly1305_ietf). A random 24-byte nonce is safe.
#define PX_AEAD_KEY   32
#define PX_AEAD_NONCE 24
#define PX_AEAD_MAC   16
void px_aead_seal(uint8_t* cipher, uint8_t mac[16], const uint8_t key[32], const uint8_t nonce[24],
                  const void* ad, size_t adlen, const void* plain, size_t n);
int px_aead_open(uint8_t* plain, const uint8_t mac[16], const uint8_t key[32], const uint8_t nonce[24],
                 const void* ad, size_t adlen, const void* cipher, size_t n);   // -1: forged or wrong key
// The easy form: out = nonce (random) | mac | cipher, n + PX_SEAL_EXTRA bytes
#define PX_SEAL_EXTRA (PX_AEAD_NONCE + PX_AEAD_MAC)
int px_seal(uint8_t* out, const uint8_t key[32], const void* ad, size_t adlen, const void* plain, size_t n);
int px_unseal(uint8_t* plain, const uint8_t key[32], const void* ad, size_t adlen, const uint8_t* in, size_t inlen);

// Signatures, Ed25519 (RFC 8032)
void px_sign_keypair(uint8_t secret[64], uint8_t pub[32], const uint8_t seed[32]);   // seed: 32 random bytes
int px_sign_new(uint8_t secret[64], uint8_t pub[32]);                                // random seed
void px_sign(uint8_t sig[64], const uint8_t secret[64], const void* msg, size_t n);
int px_verify(const uint8_t sig[64], const uint8_t pub[32], const void* msg, size_t n);   // 0 good, -1 bad

// Key exchange, X25519. px_kx gives a 32-byte key (BLAKE3 over the raw
// shared point and both public keys), the same on both sides.
int px_kx_new(uint8_t secret[32], uint8_t pub[32]);
void px_kx_public(uint8_t pub[32], const uint8_t secret[32]);
void px_kx(uint8_t key[32], const uint8_t my_secret[32], const uint8_t my_pub[32], const uint8_t their_pub[32]);
void px_x25519(uint8_t shared[32], const uint8_t secret[32], const uint8_t pub[32]);   // raw (for test vectors)

// Passwords, Argon2id with a random 16-byte salt, kept as the usual string
// "$argon2id$v=19$m=19456,t=2,p=1$<salt>$<hash>" (base64 without padding).
// Default cost: 19 MiB, 2 passes (OWASP's minimum).
#define PX_PWHASH_STR 128
int px_pwhash(char out[PX_PWHASH_STR], const char* password, size_t plen);
int px_pwhash_params(char out[PX_PWHASH_STR], const char* password, size_t plen,
                     uint32_t kib, uint32_t passes, uint32_t lanes);
int px_pwhash_verify(const char* stored, const char* password, size_t plen);   // 0 match, -1 not
// Raw Argon2id (RFC 9106), for test vectors and key stretching
int px_argon2id(uint8_t* out, uint32_t outlen, const void* pass, uint32_t plen,
                const void* salt, uint32_t slen, const void* secret, uint32_t seclen,
                const void* ad, uint32_t adlen, uint32_t kib, uint32_t passes, uint32_t lanes);

// --- App identity and secrets (stage 44) --------------------------------------
// Who this program is: signed by a key the kernel trusts, its app id, its
// entitlements and its own folder (/APPS/<id>; /APPS/UNSIGNED when unsigned).
#include "appsig.h"
int px_app_info(px_appinfo_t* out);                       // 0, or -1
// A 32-byte key only this app gets, for this context (at most 64 bytes),
// derived by the kernel from the machine key and the app's identity. The
// same app gets the same key after a reboot; unsigned programs get none.
int px_app_key(uint8_t key[32], const char* context);     // 0, or -1
// Secrets kept sealed (XChaCha20-Poly1305) with the app's key in its folder,
// SECRETS/<name>.sec. Another program can copy the file but not open it.
// name: a-z 0-9 . - _, up to 40.
int px_secret_store(const char* name, const void* data, size_t n);   // 0, or -1
long px_secret_load(const char* name, void* buf, size_t room);      // bytes, or -1
#define PX_SECRET_MAX 4096

#endif
