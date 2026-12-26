// Home folder encryption (stage 54, Vault Hop): see include/fcrypt.h.
//
// What is kept here while a user is logged in: that user's file key and
// home, and a table of the encrypted file versions it may read (first
// cluster, size, cluster generation, the version's random value), filled
// from the home's directory entries at login and by every save. A version
// whose clusters were freed since has another generation and is no longer
// found, so a later file in the same place is never decrypted by mistake.
// All of it is cold code: with no keyed user, a save or a read costs one
// test of fcrypt_on (fat32.c) or fcrypt_n (here).
//
// Stage 58 (Veil Hop): names in the open home are stored encrypted, sizes
// are padded, and the contents carry a Poly1305 tag that every read checks
// (see include/fcrypt.h for the formats).
#include <stdint.h>
#include <stddef.h>
#include "kstring.h"
#include "mm.h"
#include "fat32.h"
#include "fatname.h"
#include "fcache.h"
#include "random.h"
#include "spinlock.h"
#include "px_cold.h"
#include "serial.h"
#include "fcrypt.h"
#include "chacha_fast.h"
#include "poly1305_64.h"
#include "../../third_party/monocypher/monocypher.h"

typedef struct {
    uint32_t cluster;
    uint32_t disk;             // size in the directory entry (padded when sealed)
    uint32_t len;              // the contents' real size (sealed: from the end block)
    uint8_t gen, used, nonce[7];
    uint8_t sealed;            // stage 58 format (FCRYPT_SEALED)
    uint8_t bad;               // sealed, but its end block did not open with the key
} fent_t;

PX_BSS_LATE4 int fcrypt_on;
PX_BSS_LATE4 static int fcrypt_n;               // versions in the table
PX_BSS_LATE4 static spinlock_t fr_lock;
PX_BSS_LATE4 static fent_t* ftab;
PX_BSS_LATE4 static uint32_t fcap;              // slots in ftab (a power of two, or 0)
PX_BSS_LATE4 static uint8_t fkey[32];
PX_BSS_LATE4 static int fkey_ok;
PX_BSS_LATE4 static char fhome[FS_PATH_MAX];   // "/HOME/name"
PX_BSS_LATE4 static int fhome_len;
PX_BSS_LATE5 int fcrypt_names;                  // stage 58: a home is open (path_resolve, listings)
PX_BSS_LATE5 static uint8_t nmac[32], nenc[32]; // stage 58: the name keys, made from fkey
PX_BSS_LATE6 int fcrypt_legacy;                 // stage 58: the open home has names not stored hidden
PX_BSS_LATE6 static uint32_t fhome_gen;            // stage 58: changes with each open and close of a home

PX_COLD void crypto_wipe_bytes(void* p, uint32_t n) { if (p) crypto_wipe(p, n); }

PX_COLD void fcrypt_set_on(int on) { __atomic_store_n(&fcrypt_on, on, __ATOMIC_RELEASE); }

PX_COLD static char up(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

// --- The cipher -------------------------------------------------------------------

// XChaCha20, nonce "PXF1" | the version's 7 random bytes | 0 | first cluster
// | zeros; off counts bytes from the start of the file (a multiple of 64)
PX_COLD static void xor_at(const uint8_t key[32], const uint8_t nonce[7], uint32_t first,
                           const uint8_t* in, uint8_t* out, uint32_t len, uint64_t off) {
    uint8_t n[24];
    memset(n, 0, sizeof n);
    n[0] = 'P'; n[1] = 'X'; n[2] = 'F'; n[3] = '1';
    memcpy(n + 4, nonce, 7);
    n[12] = (uint8_t)first; n[13] = (uint8_t)(first >> 8);
    n[14] = (uint8_t)(first >> 16); n[15] = (uint8_t)(first >> 24);
    px_chacha20_x(out, in, len, key, n, off / 64);      // stage 56: vector registers
}

// --- The table of versions --------------------------------------------------------

PX_COLD static uint32_t slot_of(uint32_t cluster, uint32_t cap) {
    uint32_t h = cluster * 0x9E3779B1u;
    return (h ^ (h >> 15)) & (cap - 1);
}

// (fr_lock held) the slot for cluster, or a free one; NULL if full. A
// cluster starts one file at a time; its generation tells versions apart
PX_COLD static fent_t* find_locked(uint32_t cluster, int want_free) {
    if (!fcap) return NULL;
    uint32_t i = slot_of(cluster, fcap);
    for (uint32_t k = 0; k < fcap; k++, i = (i + 1) & (fcap - 1)) {
        fent_t* e = &ftab[i];
        if (!e->used) return want_free ? e : NULL;
        if (e->cluster == cluster) return e;
    }
    return NULL;
}

PX_COLD static int grow_locked(void) {
    uint32_t cap = fcap ? fcap * 2 : 256;
    if (cap > (1u << 20)) return 0;
    fent_t* t = (fent_t*)kmalloc(cap * sizeof(fent_t));
    if (!t) return 0;
    memset(t, 0, cap * sizeof(fent_t));
    fent_t* old = ftab;
    uint32_t oc = fcap;
    ftab = t;
    fcap = cap;
    for (uint32_t i = 0; i < oc; i++) {
        if (!old[i].used) continue;
        fent_t* e = find_locked(old[i].cluster, 1);
        if (e) *e = old[i];
    }
    if (old) { crypto_wipe(old, oc * sizeof(fent_t)); kfree(old); }
    return 1;
}

PX_COLD static void add(uint32_t cluster, uint32_t disk, uint32_t len, int sealed, const uint8_t nonce[7]) {
    if (!cluster || !disk) return;
    uint8_t gen = fat32_cluster_gen(cluster);
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    if ((uint32_t)(fcrypt_n + 1) * 4 > fcap * 3 && !grow_locked()) { spin_unlock_irqrestore(&fr_lock, fl); return; }
    fent_t* e = find_locked(cluster, 1);
    if (e) {
        if (!e->used) fcrypt_n++;
        e->cluster = cluster;
        e->disk = disk;
        e->len = len;
        e->gen = gen;
        e->used = 1;
        e->sealed = (uint8_t)sealed;
        e->bad = 0;
        memcpy(e->nonce, nonce, 7);
    }
    spin_unlock_irqrestore(&fr_lock, fl);
}

// A known version that starts at cluster (a copy), with a copy of the key
// (the key may be wiped meanwhile); 0 if none
PX_COLD static int lookup(uint32_t cluster, fent_t* out, uint8_t key[32]) {
    if (!__atomic_load_n(&fcrypt_n, __ATOMIC_ACQUIRE)) return 0;
    uint8_t gen = fat32_cluster_gen(cluster);
    int ok = 0;
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    fent_t* e = find_locked(cluster, 0);
    if (e && e->gen == gen && fkey_ok) {
        *out = *e;
        if (key) memcpy(key, fkey, 32);
        ok = 1;
    }
    spin_unlock_irqrestore(&fr_lock, fl);
    return ok;
}

// The size to show for a sealed entry: its real size when the version is
// known, else what the entry says
PX_COLD uint32_t fcrypt_size(uint32_t cluster, uint32_t disk) {
    fent_t e;
    if (lookup(cluster, &e, NULL) && e.sealed && !e.bad && e.disk == disk && e.len <= disk) return e.len;
    return disk;
}

// --- Stage 58: padded sizes and the end block ---------------------------------------

// Padme (Nikitin et al., "Reducing Metadata Leakage from Encrypted Files and
// Communication with PURBs", PETS 2019): the size is rounded so that only
// about log2(log2(size)) bits of it remain, at most 12% more. Here it covers
// the contents and the 64-byte end block, then whole 4 KB pages (a save
// starts on a 4 KB boundary of the disk, stage 54, and so also ends on one:
// no half-written 4 KB block) and whole clusters.
PX_COLD uint32_t fcrypt_disk_size(uint32_t len, uint32_t cluster_bytes) {
    uint64_t L = (uint64_t)len + FCRYPT_TAIL;
    if (L < 4096) L = 4096;
    uint32_t E = 63 - (uint32_t)__builtin_clzll(L);
    uint32_t S = 32 - (uint32_t)__builtin_clz(E);         // floor(log2 E) + 1
    uint64_t mask = (1ull << (E - S)) - 1;
    L = (L + mask) & ~mask;
    L = (L + 4095) & ~4095ull;
    if (cluster_bytes) L = (L + cluster_bytes - 1) / cluster_bytes * cluster_bytes;
    return L > 0xFFFFF000ull ? 0 : (uint32_t)L;
}

// The Poly1305 key of a version: keystream far past any file offset
#define POLY_OFF ((uint64_t)1 << 40)
_Static_assert(sizeof(fcrypt_mac_t) >= sizeof(px_poly_t), "fcrypt_mac_t too small");

PX_COLD void fcrypt_mac_init(fcrypt_mac_t* m, const uint8_t key[32], const uint8_t nonce[7], uint32_t first) {
    uint8_t z[64];
    memset(z, 0, sizeof z);
    xor_at(key, nonce, first, z, z, 64, POLY_OFF);
    px_poly_init((px_poly_t*)m, z);
    crypto_wipe(z, sizeof z);
}

PX_COLD void fcrypt_mac_add(fcrypt_mac_t* m, const uint8_t* p, uint32_t n) {
    px_poly_update((px_poly_t*)m, p, n);
}

// t holds bytes base .. disk of the file: the plain contents up to len,
// zeros after. Encrypts all but the tag (the bytes past len become
// keystream, which looks like the rest), puts the real size in the end
// block, and the tag over the contents and the end block at its end.
PX_COLD void fcrypt_seal_tail(fcrypt_mac_t* m, const uint8_t key[32], const uint8_t nonce[7], uint32_t first,
                              uint32_t disk, uint32_t len, uint32_t base, uint8_t* t) {
    uint8_t* end = t + (disk - FCRYPT_TAIL - base);
    memset(end, 0, FCRYPT_TAIL);
    for (int i = 0; i < 4; i++) end[i] = (uint8_t)(len >> (8 * i));
    xor_at(key, nonce, first, t, t, disk - 16 - base, base);
    if (len > base) px_poly_update((px_poly_t*)m, t, len - base);
    px_poly_update((px_poly_t*)m, end, FCRYPT_TAIL - 16);
    px_poly_final((px_poly_t*)m, end + FCRYPT_TAIL - 16);
}

// Open a sealed version's end block (read from the disk): its real size,
// or -1 when it is not this version's under this key
PX_COLD static int64_t tail_len(const uint8_t key[32], const fent_t* e, const uint8_t tail[FCRYPT_TAIL]) {
    uint8_t b[FCRYPT_TAIL - 16];
    xor_at(key, e->nonce, e->cluster, tail, b, sizeof b, e->disk - FCRYPT_TAIL);
    uint32_t len = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    uint8_t z = 0;
    for (uint32_t i = 4; i < sizeof b; i++) z |= b[i];
    crypto_wipe(b, sizeof b);
    if (z || len > e->disk - FCRYPT_TAIL) return -1;
    return len;
}

// Check a sealed version whose contents (as on the disk) were fed to m:
// its end block's tag, and that it says len. 1 if it is untouched
PX_COLD static int tail_ok(fcrypt_mac_t* m, const uint8_t key[32], const fent_t* e, uint32_t len) {
    uint8_t tail[FCRYPT_TAIL], tag[16];
    if (!fat32_read_tail(e->cluster, e->disk, tail)) return 0;
    px_poly_update((px_poly_t*)m, tail, FCRYPT_TAIL - 16);
    px_poly_final((px_poly_t*)m, tag);
    int ok = !crypto_verify16(tag, tail + FCRYPT_TAIL - 16) && tail_len(key, e, tail) == (int64_t)len;
    write_serial(PX_STR(" tl ")); write_serial_hex((uint64_t)tail_len(key, e, tail));
    write_serial(PX_STR(" len ")); write_serial_hex(len); write_serial(PX_STR(" disk ")); write_serial_hex(e->disk);
    write_serial(PX_STR(" t0 ")); write_serial_hex(*(uint64_t*)tail); write_serial(PX_STR("\n"));
    crypto_wipe(tag, sizeof tag);
    return ok;
}

PX_COLD static void refused(void) {
    write_serial(PX_STR("[VAULT] read refused: contents changed, or not this key\n"));
}

// Decrypt buf (the first len bytes of the file at first, as read from the
// disk) if it is a known version: 1 done, 0 not one of ours, -1 refused
// (sealed and changed, or read with the wrong size)
PX_COLD int fcrypt_open_buf(uint32_t first, uint32_t len, uint8_t* buf) {
    fent_t e;
    uint8_t key[32];
    if (!lookup(first, &e, key)) return 0;
    int r = 1;
    if (e.sealed) {
        fcrypt_mac_t m;
        fcrypt_mac_init(&m, key, e.nonce, first);
        px_poly_update((px_poly_t*)&m, buf, len);
        if (e.bad || e.len != len || !tail_ok(&m, key, &e, len)) r = -1;
        crypto_wipe(&m, sizeof m);
    } else if (e.disk != len) {
        r = 0;                         // not this version's size: leave it
    }
    if (r > 0) xor_at(key, e.nonce, first, buf, buf, len, 0);
    else if (r < 0) refused();
    crypto_wipe(key, sizeof key);
    return r;
}

// The same for a file read into pages (the file cache)
PX_COLD int fcrypt_open_pages(uint32_t first, uint32_t len, const uint64_t* phys) {
    fent_t e;
    uint8_t key[32];
    if (!lookup(first, &e, key)) return 0;
    int r = 1;
    if (e.sealed) {
        fcrypt_mac_t m;
        fcrypt_mac_init(&m, key, e.nonce, first);
        for (uint32_t i = 0; (uint64_t)i * 4096 < len; i++) {
            uint32_t n = len - i * 4096 < 4096 ? len - i * 4096 : 4096;
            px_poly_update((px_poly_t*)&m, (uint8_t*)(phys[i] + HHDM_OFFSET), n);
        }
        if (e.bad || e.len != len || !tail_ok(&m, key, &e, len)) r = -1;
        crypto_wipe(&m, sizeof m);
    } else if (e.disk != len) {
        r = 0;
    }
    if (r > 0) {
        for (uint32_t i = 0; (uint64_t)i * 4096 < len; i++) {
            uint32_t n = len - i * 4096 < 4096 ? len - i * 4096 : 4096;
            uint8_t* pg = (uint8_t*)(phys[i] + HHDM_OFFSET);
            xor_at(key, e.nonce, first, pg, pg, n, (uint64_t)i * 4096);
        }
    } else if (r < 0) {
        refused();
    }
    crypto_wipe(key, sizeof key);
    return r;
}

PX_COLD int fcrypt_begin(uint32_t first, uint32_t disk, uint32_t len, uint8_t nonce[7], uint8_t key[32]) {
    random_bytes(nonce, 7);
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    int ok = fkey_ok;
    memcpy(key, fkey, 32);
    spin_unlock_irqrestore(&fr_lock, fl);
    if (ok) add(first, disk, len, 1, nonce);
    else crypto_wipe(key, 32);
    return ok;           // 0: the user logged out meanwhile
}

PX_COLD void fcrypt_piece(const uint8_t key[32], const uint8_t nonce[7], uint32_t first,
                          const uint8_t* in, uint8_t* out, uint32_t len, uint64_t off) {
    xor_at(key, nonce, first, in, out, len, off);
}

// --- Directory entries --------------------------------------------------------------

PX_COLD int fcrypt_entry_nonce(const fat32_dirent_t* d, uint8_t n[7]) {
    if (!(d->attr & FCRYPT_MARK)) return 0;
    n[0] = d->crt_time_tenth;
    n[1] = (uint8_t)d->crt_time; n[2] = (uint8_t)(d->crt_time >> 8);
    n[3] = (uint8_t)d->crt_date; n[4] = (uint8_t)(d->crt_date >> 8);
    n[5] = (uint8_t)d->lst_acc_date; n[6] = (uint8_t)(d->lst_acc_date >> 8);
    return 1;
}

PX_COLD void fcrypt_entry_put(fat32_dirent_t* d, const uint8_t n[7]) {
    d->attr |= FCRYPT_MARK | FCRYPT_SEALED;
    d->crt_time_tenth = n[0];
    d->crt_time = (uint16_t)(n[1] | n[2] << 8);
    d->crt_date = (uint16_t)(n[3] | n[4] << 8);
    d->lst_acc_date = (uint16_t)(n[5] | n[6] << 8);
}

// --- Which saves are encrypted --------------------------------------------------------

PX_COLD int fcrypt_path(const char* path) {
    char p[FS_PATH_MAX];
    if (fs_path_join(NULL, path, p, sizeof p) < 0) return -1;
    static const char home[] __attribute__((section(".rodata.px"))) = "/HOME/";
    for (int i = 0; i < 6; i++) if (up(p[i]) != home[i]) return 0;
    int s = 6, e = s;
    while (p[e] && p[e] != '/') e++;
    if (e == s || p[e] != '/' || !p[e + 1]) return 0;     // /HOME itself, or a home folder
    int mine = 0;
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    if (fkey_ok && fhome_len == e) {
        mine = 1;
        for (int i = 0; i < e; i++) if (up(p[i]) != up(fhome[i])) { mine = 0; break; }
    }
    spin_unlock_irqrestore(&fr_lock, fl);
    if (mine) return 1;
    return users_home_keyed(p + s, e - s) ? -1 : 0;
}

// --- Stage 58: names -------------------------------------------------------------------
//
// A name inside the open home is stored as base32 (RFC 4648, upper case, no
// padding: safe in a FAT long name, which compares without case) of
// tag | ciphertext. The name's bytes are padded with zeros to a multiple of
// 16 (so only that much of its length shows); tag = BLAKE2b-128 keyed with
// nmac over the folder's first cluster and the padded name; ciphertext =
// XChaCha20 with nenc and nonce "PXN1" | tag. The same name in the same
// folder always gives the same stored name (lookups need that), in another
// folder another one, and a stored name changed on the disk no longer opens.
// Up to FCRYPT_NAME_MAX bytes (a stored name of 231 characters).

PX_COLD static void ec_wipe(void);

PX_COLD static void names_on(void) {
    ec_wipe();     // names made with keys of an earlier home
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    if (fkey_ok) {
        static const char m[] __attribute__((section(".rodata.px"))) = "proxima name tag v1";
        static const char e[] __attribute__((section(".rodata.px"))) = "proxima name key v1";
        crypto_blake2b_keyed(nmac, 32, fkey, 32, (const uint8_t*)m, sizeof m - 1);
        crypto_blake2b_keyed(nenc, 32, fkey, 32, (const uint8_t*)e, sizeof e - 1);
        __atomic_fetch_add(&fhome_gen, 1, __ATOMIC_ACQ_REL);
        __atomic_store_n(&fcrypt_names, 1, __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&fr_lock, fl);
}

PX_COLD static int name_keys(uint8_t mk[32], uint8_t ek[32]) {
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    int ok = fkey_ok && fcrypt_names;
    if (ok) { memcpy(mk, nmac, 32); memcpy(ek, nenc, 32); }
    spin_unlock_irqrestore(&fr_lock, fl);
    return ok;
}

PX_COLD static void name_tag(const uint8_t mk[32], uint32_t dir, const uint8_t* p, uint32_t n, uint8_t tag[16]) {
    crypto_blake2b_ctx c;
    uint8_t d[4] = { (uint8_t)dir, (uint8_t)(dir >> 8), (uint8_t)(dir >> 16), (uint8_t)(dir >> 24) };
    crypto_blake2b_keyed_init(&c, 16, mk, 32);
    crypto_blake2b_update(&c, d, 4);
    crypto_blake2b_update(&c, p, n);
    crypto_blake2b_final(&c, tag);
}

PX_COLD static void name_nonce(const uint8_t tag[16], uint8_t n[24]) {
    memset(n, 0, 24);
    n[0] = 'P'; n[1] = 'X'; n[2] = 'N'; n[3] = '1';
    memcpy(n + 4, tag, 16);
}

PX_COLD static char b32(uint32_t v) { return (char)(v < 26 ? 'A' + v : '2' + (v - 26)); }

PX_COLD int fcrypt_name_enc(uint32_t dir, const char* s, int len, char* out) {
    if (len < 1 || len > FCRYPT_NAME_MAX) return -1;
    uint8_t mk[32], ek[32], b[16 + FCRYPT_NAME_MAX], nn[24];
    if (!name_keys(mk, ek)) return -1;
    uint32_t pl = ((uint32_t)len + 15) & ~15u;
    memset(b, 0, sizeof b);
    memcpy(b + 16, s, (uint32_t)len);
    name_tag(mk, dir, b + 16, pl, b);
    name_nonce(b, nn);
    crypto_chacha20_x(b + 16, b + 16, pl, ek, nn, 0);
    uint32_t bits = 0, acc = 0, o = 0;
    for (uint32_t i = 0; i < 16 + pl; i++) {
        acc = (acc << 8) | b[i];
        bits += 8;
        while (bits >= 5) { out[o++] = b32((acc >> (bits - 5)) & 31); bits -= 5; }
    }
    if (bits) out[o++] = b32((acc << (5 - bits)) & 31);
    out[o] = 0;
    crypto_wipe(mk, sizeof mk);
    crypto_wipe(ek, sizeof ek);
    crypto_wipe(b, sizeof b);
    return (int)o;
}

// The stored names that lookups made last, parsed, so a path that is used
// again (stat, open, unlink of the same files) costs no BLAKE2b, XChaCha20,
// base32 or long-name parse: those made stat in the open home about 4 times
// stage 57's. 64 slots, picked by folder and name. Lookups run on many cores
// at once and read without a lock: a slot's seq is odd while it is written.
// Writers (a miss, a wipe) take ec_lock. The plain names are wiped when the
// home closes or its keys change. len 0: an empty slot.
typedef struct {
    uint32_t seq, dir;
    uint32_t len;
    uint8_t name[FCRYPT_NAME_MAX];
    fat_name_t nm;
} ename_t;
#define EC_SLOTS 64
PX_BSS_LATE6 static ename_t ecache[EC_SLOTS];
PX_BSS_LATE6 static spinlock_t ec_lock;

PX_COLD static uint32_t ec_slot(uint32_t dir, const char* s, int len) {
    uint32_t h = 2166136261u ^ (dir * 0x9E3779B1u);
    for (int i = 0; i < len; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return (h ^ (h >> 15)) & (EC_SLOTS - 1);
}

PX_COLD static void ec_wipe(void) {
    uint64_t fl = spin_lock_irqsave(&ec_lock);
    for (int i = 0; i < EC_SLOTS; i++) {
        ename_t* e = &ecache[i];
        if (!e->len && !e->dir) continue;
        __atomic_store_n(&e->seq, e->seq + 1, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        e->len = 0;
        e->dir = 0;
        crypto_wipe(e->name, sizeof e->name);
        crypto_wipe(&e->nm, sizeof e->nm);
        __atomic_store_n(&e->seq, e->seq + 1, __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&ec_lock, fl);
}

PX_COLD static int ec_get(uint32_t dir, const char* s, int len, fat_name_t* out) {
    ename_t* e = &ecache[ec_slot(dir, s, len)];
    uint32_t q = __atomic_load_n(&e->seq, __ATOMIC_ACQUIRE);
    if (q & 1) return 0;
    if (e->len != (uint32_t)len || e->dir != dir) return 0;
    for (int i = 0; i < len; i++) if (e->name[i] != (uint8_t)s[i]) return 0;
    // The parts in use: the name's units and the fields after the unit array
    int n = e->nm.n;
    if (n < 0 || n > FAT_LFN_MAX) return 0;
    memcpy(out->u, e->nm.u, (size_t)n * 2);
    memcpy(&out->n, &e->nm.n, sizeof *out - offsetof(fat_name_t, n));
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return __atomic_load_n(&e->seq, __ATOMIC_RELAXED) == q && e->len == (uint32_t)len;
}

PX_COLD static void ec_put(uint32_t dir, const char* s, int len, const fat_name_t* nm) {
    ename_t* e = &ecache[ec_slot(dir, s, len)];
    uint64_t fl = spin_lock_irqsave(&ec_lock);
    if (__atomic_load_n(&fcrypt_names, __ATOMIC_ACQUIRE)) {   // not after the home closed
        __atomic_store_n(&e->seq, e->seq + 1, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        e->dir = dir;
        e->len = (uint32_t)len;
        memcpy(e->name, s, (size_t)len);
        memcpy(&e->nm, nm, sizeof *nm);
        __atomic_store_n(&e->seq, e->seq + 1, __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&ec_lock, fl);
}

// s (n bytes) has the shape of a stored name: base32 of a 16-byte tag and a
// multiple of 16 bytes. A plain name of that shape is not looked for as it is
// unless the home has such names (fcrypt_legacy).
PX_COLD int fcrypt_name_looks_stored(const char* s, int n) {
    uint32_t bytes = (uint32_t)n * 5 / 8;
    if (n < 52 || bytes % 16 || bytes > 16 + FCRYPT_NAME_MAX || (bytes * 8 + 4) / 5 != (uint32_t)n) return 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '2' && c <= '7'))) return 0;
    }
    return 1;
}

// The plain name s (len bytes) in folder dir as the parsed name stored on
// the disk. 0 when s is not a valid name or the home's names are not open.
// A name on the way to the open home (outside it: stored as it is), parsed,
// from the same cache. A folder is either inside the home or not, so a
// folder and a name never stand for both kinds.
PX_COLD int fcrypt_name_plain(uint32_t dir, const char* s, int len, fat_name_t* out) {
    if (len >= 1 && len <= FCRYPT_NAME_MAX && ec_get(dir, s, len, out)) return 1;
    if (!fat_name_parse(s, len, out)) return 0;
    if (len >= 1 && len <= FCRYPT_NAME_MAX) ec_put(dir, s, len, out);
    return 1;
}

PX_COLD int fcrypt_name_stored(uint32_t dir, const char* s, int len, fat_name_t* out) {
    if (len < 1 || len > FCRYPT_NAME_MAX) return 0;
    if (ec_get(dir, s, len, out)) return 1;
    if (!fat_name_parse(s, len, out)) return 0;     // the plain name must be a valid one
    char enc[240];
    int el = fcrypt_name_enc(dir, s, len, enc);
    if (el < 0 || !fat_name_parse(enc, el, out)) return 0;
    ec_put(dir, s, len, out);
    return 1;
}

PX_COLD int fcrypt_name_dec(uint32_t dir, const char* s, int n, char* out, int cap) {
    uint32_t bytes = (uint32_t)n * 5 / 8;
    if (n < 52 || bytes % 16 || bytes > 16 + FCRYPT_NAME_MAX || (bytes * 8 + 4) / 5 != (uint32_t)n) return 0;
    uint8_t b[16 + FCRYPT_NAME_MAX], mk[32], ek[32], nn[24], tag[16];
    uint32_t acc = 0, bits = 0, o = 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        uint32_t v;
        if (c >= 'A' && c <= 'Z') v = (uint32_t)(c - 'A');
        else if (c >= 'a' && c <= 'z') v = (uint32_t)(c - 'a');
        else if (c >= '2' && c <= '7') v = (uint32_t)(c - '2') + 26;
        else return 0;
        acc = (acc << 5) | v;
        bits += 5;
        if (bits >= 8) { b[o++] = (uint8_t)(acc >> (bits - 8)); bits -= 8; }
    }
    if (acc & ((1u << bits) - 1)) return 0;          // left-over bits must be zero
    if (!name_keys(mk, ek)) return 0;
    uint32_t pl = bytes - 16;
    name_nonce(b, nn);
    crypto_chacha20_x(b + 16, b + 16, pl, ek, nn, 0);
    name_tag(mk, dir, b + 16, pl, tag);
    int ok = !crypto_verify16(tag, b);
    uint32_t len = pl;
    while (len && !b[16 + len - 1]) len--;
    for (uint32_t i = 0; ok && i < len; i++) if (!b[16 + i] || b[16 + i] == '/') ok = 0;
    if (ok && (int)len < cap && len + 16 > pl) {
        memcpy(out, b + 16, len);
        out[len] = 0;
    } else {
        ok = 0;
    }
    crypto_wipe(mk, sizeof mk);
    crypto_wipe(ek, sizeof ek);
    crypto_wipe(b, sizeof b);
    return ok ? (int)len : 0;
}

// Where the hidden part of path starts: the byte after "/HOME/<name>/" when
// path is inside the open home (and goes further), else 0
// Lookups ask this for every path while a home is open, so it reads without
// the lock: fhome and fhome_len change only between a close and the next
// open, which both move fhome_gen (under fr_lock). A read that saw it move
// asks again under the lock.
PX_COLD int fcrypt_home_prefix(const char* path) {
    uint32_t g = __atomic_load_n(&fhome_gen, __ATOMIC_ACQUIRE);
    if (!__atomic_load_n(&fcrypt_names, __ATOMIC_ACQUIRE)) return 0;
    int n = __atomic_load_n(&fhome_len, __ATOMIC_RELAXED), at = 0;
    if (n > 0 && n < FS_PATH_MAX - 1) {
        at = n + 1;
        for (int i = 0; i < n; i++) if (up(path[i]) != up(fhome[i])) { at = 0; break; }
        if (at && (path[n] != '/' || !path[n + 1])) at = 0;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&fhome_gen, __ATOMIC_RELAXED) == g) return at;
    at = 0;
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    if (fcrypt_names && fhome_len) {
        at = fhome_len + 1;
        for (int i = 0; i < fhome_len; i++) if (up(path[i]) != up(fhome[i])) { at = 0; break; }
        if (at && (path[fhome_len] != '/' || !path[fhome_len + 1])) at = 0;
    }
    spin_unlock_irqrestore(&fr_lock, fl);
    return at;
}

// After the login scan: the real size of each sealed version, from its end
// block. Returns how many did not open with the key (an old key's files)
PX_COLD static uint32_t sizes_from_tails(void) {
    uint32_t bad = 0;
    for (uint32_t i = 0;; i++) {
        fent_t e;
        uint8_t key[32], tail[FCRYPT_TAIL];
        uint64_t fl = spin_lock_irqsave(&fr_lock);
        int more = i < fcap, take = 0;
        if (more && ftab[i].used && ftab[i].sealed && !ftab[i].len && !ftab[i].bad && fkey_ok) {
            e = ftab[i];
            memcpy(key, fkey, 32);
            take = 1;
        }
        spin_unlock_irqrestore(&fr_lock, fl);
        if (!more) break;
        if (!take) continue;
        int64_t len = fat32_read_tail(e.cluster, e.disk, tail) ? tail_len(key, &e, tail) : -1;
        crypto_wipe(key, sizeof key);
        fl = spin_lock_irqsave(&fr_lock);
        fent_t* f = find_locked(e.cluster, 0);
        if (f && f->gen == e.gen) {
            if (len < 0) { f->bad = 1; bad++; }
            else f->len = (uint32_t)len;
        }
        spin_unlock_irqrestore(&fr_lock, fl);
    }
    return bad;
}

// --- Login and logout ---------------------------------------------------------------

#define SCAN_DIRS 512
struct scan {
    uint32_t dirs[SCAN_DIRS];
    int n, base;
    uint32_t files;
};

PX_COLD static int scan_cb(const char* name, int len, const fat32_dirent_t* d, uint32_t slot, void* x) {
    (void)slot;
    struct scan* s = (struct scan*)x;
    if (!name) { s->n = s->base; return 0; }        // the folder changed: start it over
    // A name kept from before stage 58 is found only by a second search as it is
    if (!fcrypt_name_looks_stored(name, len)) __atomic_store_n(&fcrypt_legacy, 1, __ATOMIC_RELAXED);
    uint32_t c = ((uint32_t)d->fst_clus_hi << 16) | d->fst_clus_lo;
    if (d->attr & 0x10) {
        if (c >= 2 && s->n < SCAN_DIRS) s->dirs[s->n++] = c;
        else if (c >= 2) __atomic_store_n(&fcrypt_legacy, 1, __ATOMIC_RELAXED);   // not looked at: may have some
        return 0;
    }
    uint8_t nonce[7];
    if (c >= 2 && d->file_size && fcrypt_entry_nonce(d, nonce)) {
        int sealed = (d->attr & FCRYPT_SEALED) != 0;
        add(c, d->file_size, sealed ? 0 : d->file_size, sealed, nonce);   // sealed: size from its end block
        fcache_forget_cluster(c);     // a copy cached while locked holds the encrypted bytes
        s->files++;
    }
    return 0;
}

PX_COLD int fcrypt_unlock(const char* home, const uint8_t key[32]) {
    fcrypt_lock();
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    memcpy(fkey, key, 32);
    int n = 0;
    while (home[n] && n < FS_PATH_MAX - 1) { fhome[n] = home[n]; n++; }
    fhome[n] = 0;
    fhome_len = n;
    fkey_ok = 1;
    spin_unlock_irqrestore(&fr_lock, fl);
    fat32_info_t in;
    if (fat32_lookup(home, &in, 0) != FSE_OK || !(in.attr & 0x10)) return 0;
    struct scan* s = (struct scan*)kmalloc(sizeof *s);
    if (!s) return 0;
    s->n = 0;
    s->files = 0;
    s->dirs[s->n++] = in.cluster;
    // Each folder in turn: its files go in the table, its folders on the list
    for (int i = 0; i < s->n; i++) {
        s->base = s->n;
        fat32_list_dir(s->dirs[i], 0, scan_cb, s, NULL);
    }
    uint32_t files = s->files;
    kfree(s);
    uint32_t bad = sizes_from_tails();
    names_on();
    write_serial(PX_STR("[VAULT] home open, encrypted files "));
    write_serial_hex(files);
    if (bad) { write_serial(PX_STR(" not opening ")); write_serial_hex(bad); }
    write_serial(PX_STR("\n"));
    return 1;
}

PX_COLD void fcrypt_lock(void) {
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    fent_t* t = ftab;
    uint32_t cap = fcap;
    int was = fkey_ok;
    ftab = NULL;
    fcap = 0;
    __atomic_store_n(&fcrypt_n, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&fcrypt_names, 0, __ATOMIC_RELEASE);
    __atomic_fetch_add(&fhome_gen, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&fcrypt_legacy, 0, __ATOMIC_RELEASE);
    crypto_wipe(nmac, sizeof nmac);
    crypto_wipe(nenc, sizeof nenc);
    crypto_wipe(fkey, sizeof fkey);
    fkey_ok = 0;
    fhome[0] = 0;
    fhome_len = 0;
    spin_unlock_irqrestore(&fr_lock, fl);
    ec_wipe();     // the plain names lookups remembered
    // Its decrypted copies leave the file cache (programs that still hold
    // one keep it until they let go: the user's programs end at logout)
    for (uint32_t i = 0; i < cap; i++) if (t[i].used) fcache_forget_cluster(t[i].cluster);
    if (t) { crypto_wipe(t, cap * sizeof(fent_t)); kfree(t); }
    if (was) write_serial(PX_STR("[VAULT] home closed\n"));
}

PX_COLD int fcrypt_key(uint8_t out[32]) {
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    int ok = fkey_ok;
    if (ok) memcpy(out, fkey, 32);
    spin_unlock_irqrestore(&fr_lock, fl);
    return ok;
}

// --- Reading --------------------------------------------------------------------------

PX_SIDE uint32_t fcrypt_read_file(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    uint32_t n = fat32_read_file(start_cluster, file_size, out);
    if (__builtin_expect(fcrypt_n, 0) && n == file_size && fcrypt_open_buf(start_cluster, n, out) < 0) {
        crypto_wipe(out, n);
        return 0;
    }
    return n;
}

PX_SIDE int fcrypt_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys) {
    int ok = fat32_read_pages(start_cluster, file_size, phys);
    if (__builtin_expect(fcrypt_n, 0) && ok && fcrypt_open_pages(start_cluster, file_size, phys) < 0) ok = 0;
    return ok;
}

// Stage 58: the lock helper the open-home code shares (spin_lock_slow.224,
// near the end of the kernel's hot code with terminal_post after it) came
// out 11 bytes shorter once the name cache took a lock too. This filler,
// listed after it in kernel/layout.order, keeps terminal_post where it was.
PX_PAD(veil_pad, 11)
