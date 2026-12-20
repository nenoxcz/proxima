// crypto_test.c - libpxcrypto against published test vectors, on the host:
// SHA-256 (FIPS 180-4 examples), HMAC-SHA256 (RFC 4231 case 2), BLAKE3
// (official test_vectors.json: hash, keyed, derive_key), Ed25519 (RFC 8032
// test 1 and 2), X25519 (RFC 7748 6.1), XChaCha20-Poly1305
// (draft-irtf-cfrg-xchacha-03 A.3.1), Argon2id (RFC 9106 5.3), plus the
// Proxima layer: seal/open, key exchange agreement, password strings.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "px_crypto.h"

static int failures;
static void check(int ok, const char* what) {
    if (!ok) { printf("crypto_test: FAIL %s\n", what); failures++; }
}

static size_t unhex(uint8_t* out, const char* h) {
    size_t n = 0;
    for (; h[0] && h[1]; h += 2) {
        unsigned v;
        sscanf(h, "%2x", &v);
        out[n++] = (uint8_t)v;
    }
    return n;
}

static int is_hex(const uint8_t* got, size_t n, const char* h) {
    uint8_t want[512];
    size_t m = unhex(want, h);
    return m == n && !memcmp(got, want, n);
}

int main(void) {
    uint8_t out[64], buf[1024];

    // SHA-256
    px_sha256(out, "abc", 3);
    check(is_hex(out, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "sha256 abc");
    px_sha256(out, "", 0);
    check(is_hex(out, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "sha256 empty");
    const char* s448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    px_sha256(out, s448, strlen(s448));
    check(is_hex(out, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"), "sha256 448 bits");
    {
        px_sha256_ctx c;
        px_sha256_init(&c);
        memset(buf, 'a', 1000);
        for (int i = 0; i < 1000; i++) px_sha256_update(&c, buf, 1000);
        px_sha256_final(&c, out);
        check(is_hex(out, 32, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"), "sha256 million a");
    }
    px_hmac_sha256(out, "Jefe", 4, "what do ya want for nothing?", 28);
    check(is_hex(out, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"), "hmac-sha256 rfc4231 2");

    // BLAKE3: input byte i is i % 251
    static uint8_t in[102400];
    for (size_t i = 0; i < sizeof in; i++) in[i] = (uint8_t)(i % 251);
    static const struct { size_t len; const char *h, *k, *d; } b3[] = {
        { 0, "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262",
             "92b2b75604ed3c761f9d6f62392c8a9227ad0ea3f09573e783f1498a4ed60d26",
             "2cc39783c223154fea8dfb7c1b1660f2ac2dcbd1c1de8277b0b0dd39b7e50d7d" },
        { 1, "2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213",
             "6d7878dfff2f485635d39013278ae14f1454b8c0a3a2d34bc1ab38228a80c95b",
             "b3e2e340a117a499c6cf2398a19ee0d29cca2bb7404c73063382693bf66cb06c" },
        { 1023, "10108970eeda3eb932baac1428c7a2163b0e924c9a9e25b35bba72b28f70bd11",
                "c951ecdf03288d0fcc96ee3413563d8a6d3589547f2c2fb36d9786470f1b9d6e",
                "74a16c1c3d44368a86e1ca6df64be6a2f64cce8f09220787450722d85725dea5" },
        { 1024, "42214739f095a406f3fc83deb889744ac00df831c10daa55189b5d121c855af7",
                "75c46f6f3d9eb4f55ecaaee480db732e6c2105546f1e675003687c31719c7ba4",
                "7356cd7720d5b66b6d0697eb3177d9f8d73a4a5c5e968896eb6a689684302706" },
        { 1025, "d00278ae47eb27b34faecf67b4fe263f82d5412916c1ffd97c8cb7fb814b8444",
                "357dc55de0c7e382c900fd6e320acc04146be01db6a8ce7210b7189bd664ea69",
                "effaa245f065fbf82ac186839a249707c3bddf6d3fdda22d1b95a3c970379bcb" },
#include "crypto_test_b3.h"
    };
    const uint8_t* key = (const uint8_t*)"whats the Elvish word for friend";
    const char* ctx = "BLAKE3 2019-12-27 16:29:52 test vectors context";
    for (size_t i = 0; i < sizeof b3 / sizeof b3[0]; i++) {
        char what[64];
        snprintf(what, sizeof what, "blake3 len %zu", b3[i].len);
        px_hash(out, in, b3[i].len);
        check(is_hex(out, 32, b3[i].h), what);
        px_hash_keyed(out, key, in, b3[i].len);
        check(is_hex(out, 32, b3[i].k), what);
        px_kdf(out, 32, ctx, in, b3[i].len);
        check(is_hex(out, 32, b3[i].d), what);
    }

    // Ed25519, RFC 8032 7.1 tests 1 and 2
    uint8_t seed[32], sk[64], pk[32], sig[64], msg[8];
    unhex(seed, "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
    px_sign_keypair(sk, pk, seed);
    check(is_hex(pk, 32, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"), "ed25519 test 1 public key");
    px_sign(sig, sk, "", 0);
    check(is_hex(sig, 64, "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"), "ed25519 test 1 signature");
    check(px_verify(sig, pk, "", 0) == 0, "ed25519 test 1 verifies");
    unhex(seed, "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb");
    px_sign_keypair(sk, pk, seed);
    check(is_hex(pk, 32, "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"), "ed25519 test 2 public key");
    msg[0] = 0x72;
    px_sign(sig, sk, msg, 1);
    check(is_hex(sig, 64, "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"), "ed25519 test 2 signature");
    msg[0] ^= 1;
    check(px_verify(sig, pk, msg, 1) == -1, "ed25519 changed message refused");
    msg[0] ^= 1; sig[10] ^= 4;
    check(px_verify(sig, pk, msg, 1) == -1, "ed25519 changed signature refused");

    // X25519, RFC 7748 6.1
    uint8_t ask[32], apk[32], bsk[32], bpk[32], sh1[32], sh2[32];
    unhex(ask, "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    unhex(bsk, "5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb");
    px_kx_public(apk, ask);
    px_kx_public(bpk, bsk);
    check(is_hex(apk, 32, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a"), "x25519 alice public");
    check(is_hex(bpk, 32, "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f"), "x25519 bob public");
    px_x25519(sh1, ask, bpk);
    px_x25519(sh2, bsk, apk);
    check(is_hex(sh1, 32, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742") && !memcmp(sh1, sh2, 32), "x25519 shared");
    px_kx(sh1, ask, apk, bpk);
    px_kx(sh2, bsk, bpk, apk);
    check(!memcmp(sh1, sh2, 32), "px_kx same key on both sides");

    // XChaCha20-Poly1305, draft-irtf-cfrg-xchacha-03 A.3.1
    const char* pt = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    size_t ptl = strlen(pt);
    uint8_t ad[12], k32[32], nonce[24], ct[256], mac[16], back[256];
    unhex(ad, "50515253c0c1c2c3c4c5c6c7");
    unhex(k32, "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
    unhex(nonce, "404142434445464748494a4b4c4d4e4f5051525354555657");
    px_aead_seal(ct, mac, k32, nonce, ad, 12, pt, ptl);
    check(is_hex(ct, ptl, "bd6d179d3e83d43b9576579493c0e939572a1700252bfaccbed2902c21396cbb731c7f1b0b4aa6440bf3a82f4eda7e39ae64c6708c54c216cb96b72e1213b4522f8c9ba40db5d945b11b69b982c1bb9e3f3fac2bc369488f76b2383565d3fff921f9664c97637da9768812f615c68b13b52e"), "xchacha20-poly1305 cipher text");
    check(is_hex(mac, 16, "c0875924c1c7987947deafd8780acf49"), "xchacha20-poly1305 tag");
    check(px_aead_open(back, mac, k32, nonce, ad, 12, ct, ptl) == 0 && !memcmp(back, pt, ptl), "xchacha20-poly1305 opens");
    ct[3] ^= 1;
    check(px_aead_open(back, mac, k32, nonce, ad, 12, ct, ptl) == -1, "xchacha20-poly1305 changed cipher text refused");

    // Argon2id, RFC 9106 5.3
    uint8_t pw[32], salt[16], secret[8], a2ad[12];
    memset(pw, 1, 32); memset(salt, 2, 16); memset(secret, 3, 8); memset(a2ad, 4, 12);
    check(px_argon2id(out, 32, pw, 32, salt, 16, secret, 8, a2ad, 12, 32, 3, 4) == 0 &&
          is_hex(out, 32, "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659"), "argon2id rfc9106");

    // The Proxima layer
    uint8_t sealed[200], opened[200];
    check(px_seal(sealed, k32, "x", 1, "secret message", 14) == 0, "seal");
    check(px_unseal(opened, k32, "x", 1, sealed, 14 + PX_SEAL_EXTRA) == 0 && !memcmp(opened, "secret message", 14), "open");
    check(px_unseal(opened, k32, "y", 1, sealed, 14 + PX_SEAL_EXTRA) == -1, "open with other ad refused");
    char str[PX_PWHASH_STR];
    check(px_pwhash_params(str, "hunter2", 7, 256, 2, 1) == 0 && !strncmp(str, "$argon2id$v=19$m=256,t=2,p=1$", 29), "password string");
    check(px_pwhash_verify(str, "hunter2", 7) == 0, "password verifies");
    check(px_pwhash_verify(str, "hunter3", 7) == -1, "wrong password refused");
    check(px_equal("abcd", "abcd", 4) == 0 && px_equal("abcd", "abce", 4) == -1, "constant-time compare");

    if (failures) { printf("crypto_test: %d failures\n", failures); return 1; }
    printf("crypto_test: SHA-256, HMAC, BLAKE3, Ed25519, X25519, XChaCha20-Poly1305, Argon2id vectors ok\n");
    return 0;
}
