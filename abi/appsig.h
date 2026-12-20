// App identity (stage 44, Sign Hop): the signature block at the end of a
// program file, and what the kernel keeps about a signed program.
// Shared by the kernel, the crypto library (user/crypto) and the host signing
// tool (tools/pxsign.c): plain C, no kernel types.
#ifndef PROXIMA_APPSIG_H
#define PROXIMA_APPSIG_H
#include <stdint.h>

// The last 256 bytes of a signed program. ELF loaders read only what the
// headers point at, so the block rides along at the end of the file.
//   digest = BLAKE2b-512 of the file before the block
//   sig    = Ed25519 (RFC 8032) over bytes 0..191 of the block
#define PXSIG_MAGIC   "PXSIG01"           // 8 bytes with its NUL
#define PXSIG_SIZE    256
#define PXSIG_SIGNED  192                 // bytes the signature covers
#define PXSIG_ID_MAX  64                  // app id with its NUL

typedef struct {
    char     magic[8];
    uint32_t version;                     // 1
    uint32_t size;                        // PXSIG_SIZE
    uint64_t body_len;                    // file size - PXSIG_SIZE
    uint32_t ent;                         // APP_ENT_* the program may have
    uint32_t flags;                       // 0
    char     id[PXSIG_ID_MAX];            // "proxima.cmp": a-z 0-9 . - _
    uint8_t  key[32];                     // signer's Ed25519 public key
    uint8_t  digest[64];
    uint8_t  sig[64];
} pxsig_t;

// Entitlements: the low six bits are the CAP_* abilities it may keep
// (and'ed with what its parent has); the rest are not abilities
#define APP_ENT_FS_READ   0x01
#define APP_ENT_FS_WRITE  0x02
#define APP_ENT_SPAWN     0x04
#define APP_ENT_NET       0x08
#define APP_ENT_KILL      0x10
#define APP_ENT_ADMIN     0x20
#define APP_ENT_CAPS      0x3F
#define APP_ENT_FS_ALL    0x100           // not kept in its own folder (system tools)

// What SYS_APP_INFO returns
typedef struct {
    uint32_t is_signed;                   // 1 signed by a key this kernel trusts
    uint32_t ent;
    char     id[PXSIG_ID_MAX];            // "" when unsigned
    char     home[96];                    // its own folder: /APPS/<id>, /APPS/UNSIGNED
} px_appinfo_t;

_Static_assert(sizeof(pxsig_t) == PXSIG_SIZE, "signature block size");

#define APP_KEY_CTX_MAX 64

#endif
