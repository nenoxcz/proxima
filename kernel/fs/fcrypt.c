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
#include "../../third_party/monocypher/monocypher.h"

typedef struct {
    uint32_t cluster, size;
    uint8_t gen, used, nonce[7];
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

// (fr_lock held) the slot for cluster/size, or a free one; NULL if full
PX_COLD static fent_t* find_locked(uint32_t cluster, uint32_t size, int want_free) {
    if (!fcap) return NULL;
    uint32_t i = slot_of(cluster, fcap);
    for (uint32_t k = 0; k < fcap; k++, i = (i + 1) & (fcap - 1)) {
        fent_t* e = &ftab[i];
        if (!e->used) return want_free ? e : NULL;
        if (e->cluster == cluster && e->size == size) return e;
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
        fent_t* e = find_locked(old[i].cluster, old[i].size, 1);
        if (e) *e = old[i];
    }
    if (old) { crypto_wipe(old, oc * sizeof(fent_t)); kfree(old); }
    return 1;
}

PX_COLD static void add(uint32_t cluster, uint32_t size, const uint8_t nonce[7]) {
    if (!cluster || !size) return;
    uint8_t gen = fat32_cluster_gen(cluster);
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    if ((uint32_t)(fcrypt_n + 1) * 4 > fcap * 3 && !grow_locked()) { spin_unlock_irqrestore(&fr_lock, fl); return; }
    fent_t* e = find_locked(cluster, size, 1);
    if (e) {
        if (!e->used) fcrypt_n++;
        e->cluster = cluster;
        e->size = size;
        e->gen = gen;
        e->used = 1;
        memcpy(e->nonce, nonce, 7);
    }
    spin_unlock_irqrestore(&fr_lock, fl);
}

// The key and nonce for a known version (copies: the key may be wiped meanwhile)
PX_COLD static int lookup(uint32_t cluster, uint32_t size, uint8_t key[32], uint8_t nonce[7]) {
    if (!__atomic_load_n(&fcrypt_n, __ATOMIC_ACQUIRE)) return 0;
    uint8_t gen = fat32_cluster_gen(cluster);
    int ok = 0;
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    fent_t* e = find_locked(cluster, size, 0);
    if (e && e->gen == gen && fkey_ok) {
        memcpy(key, fkey, 32);
        memcpy(nonce, e->nonce, 7);
        ok = 1;
    }
    spin_unlock_irqrestore(&fr_lock, fl);
    return ok;
}

PX_COLD int fcrypt_known(uint32_t first, uint32_t size, uint8_t* buf, uint32_t len, uint64_t off) {
    uint8_t key[32], nonce[7];
    if (!lookup(first, size, key, nonce)) return 0;
    xor_at(key, nonce, first, buf, buf, len, off);
    crypto_wipe(key, sizeof key);
    return 1;
}

PX_COLD int fcrypt_begin(uint32_t first, uint32_t size, uint8_t nonce[7], uint8_t key[32]) {
    random_bytes(nonce, 7);
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    int ok = fkey_ok;
    memcpy(key, fkey, 32);
    spin_unlock_irqrestore(&fr_lock, fl);
    if (ok) add(first, size, nonce);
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
    d->attr |= FCRYPT_MARK;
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

// --- Login and logout ---------------------------------------------------------------

#define SCAN_DIRS 512
struct scan {
    uint32_t dirs[SCAN_DIRS];
    int n, base;
    uint32_t files;
};

PX_COLD static int scan_cb(const char* name, int len, const fat32_dirent_t* d, uint32_t slot, void* x) {
    (void)len; (void)slot;
    struct scan* s = (struct scan*)x;
    if (!name) { s->n = s->base; return 0; }        // the folder changed: start it over
    uint32_t c = ((uint32_t)d->fst_clus_hi << 16) | d->fst_clus_lo;
    if (d->attr & 0x10) {
        if (c >= 2 && s->n < SCAN_DIRS) s->dirs[s->n++] = c;
        return 0;
    }
    uint8_t nonce[7];
    if (c >= 2 && d->file_size && fcrypt_entry_nonce(d, nonce)) {
        add(c, d->file_size, nonce);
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
    write_serial(PX_STR("[VAULT] home open, encrypted files "));
    write_serial_hex(files);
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
    crypto_wipe(fkey, sizeof fkey);
    fkey_ok = 0;
    fhome[0] = 0;
    fhome_len = 0;
    spin_unlock_irqrestore(&fr_lock, fl);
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
    if (__builtin_expect(fcrypt_n, 0) && n == file_size) fcrypt_known(start_cluster, file_size, out, n, 0);
    return n;
}

PX_SIDE int fcrypt_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys) {
    int ok = fat32_read_pages(start_cluster, file_size, phys);
    if (__builtin_expect(fcrypt_n, 0) && ok) {
        uint8_t key[32], nonce[7];
        if (lookup(start_cluster, file_size, key, nonce)) {
            for (uint32_t i = 0; (uint64_t)i * 4096 < file_size; i++) {
                uint32_t len = file_size - i * 4096 < 4096 ? file_size - i * 4096 : 4096;
                uint8_t* pg = (uint8_t*)(phys[i] + HHDM_OFFSET);
                xor_at(key, nonce, start_cluster, pg, pg, len, (uint64_t)i * 4096);
            }
            crypto_wipe(key, sizeof key);
        }
    }
    return ok;
}
