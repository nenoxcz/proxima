// App identity (stage 44, Sign Hop): the signature block at the end of a
// program file, and what the kernel keeps about a signed program.
// Shared by the kernel, the crypto library (user/crypto) and the host signing
// tool (tools/pxsign.c): plain C, no kernel types.
#ifndef PROXIMA_APPSIG_H
#define PROXIMA_APPSIG_H
#include <stdint.h>

// The last 256 bytes of a signed program. ELF loaders read only what the
// headers point at, so the block rides along at the end of the file.
//   sig    = Ed25519 (RFC 8032) over bytes 0..191 of the block
// Version 1 (the kernel, which the boot loader reads whole):
//   file   = body | block
//   digest = BLAKE2b-512 of the body
// Version 2 (programs, stage 46): the body is zero-padded to whole 4 KB
// pages and followed by a table with the BLAKE2b-256 hash of each page, so
// the kernel checks only the pages a program actually touches, as it touches
// them (the way Apple's code signatures work), not the whole file at start
//   file   = body (body_len, a multiple of 4096) | table | block
//   table  = PXSIG_PAGE_HASH bytes per body page
//   digest = BLAKE2b-512 of the table
#define PXSIG_MAGIC   "PXSIG01"           // 8 bytes with its NUL
#define PXSIG_SIZE    256
#define PXSIG_SIGNED  192                 // bytes the signature covers
#define PXSIG_ID_MAX  64                  // app id with its NUL
#define PXSIG_PAGE      4096              // version 2: bytes per hashed page
#define PXSIG_PAGE_HASH 32                // version 2: BLAKE2b-256 per page

typedef struct {
    char     magic[8];
    uint32_t version;                     // 1 or 2
    uint32_t size;                        // PXSIG_SIZE
    uint64_t body_len;                    // v1: file size - PXSIG_SIZE; v2: padded body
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
// Stage 55: devices it may ask the person for (SYS_ASK)
#define APP_ENT_KEYS      0x200
#define APP_ENT_POINTER   0x400
#define APP_ENT_SCREEN    0x800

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
