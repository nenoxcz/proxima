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
#include "sched.h"
#include "smp.h"
#include "lapic.h"
#include "terminal.h"
#include "fcrypt.h"
#include "chacha_fast.h"
#include "poly1305_64.h"
#include "tpm.h"
#include "app.h"
#include "../../third_party/monocypher/monocypher.h"

typedef struct {
    uint32_t cluster;
    uint32_t disk;             // size in the directory entry (padded when sealed)
    uint32_t len;              // the contents' real size (sealed: from the end block)
    uint8_t gen, used, nonce[7];
    uint8_t sealed;            // stage 58 format (FCRYPT_SEALED)
    uint8_t bad;               // sealed, but its end block did not open with the key
    uint8_t held;              // stage 59: kept closed by the home check (vault accept)
    uint64_t vgen;             // stage 59: the version's number in the home (0: older format)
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
PX_COLD static int bdiff7(const uint8_t* a, const uint8_t* b) { uint8_t z = 0; for (int i = 0; i < 7; i++) z |= a[i] ^ b[i]; return z; }
PX_COLD static int bdiff8(const uint8_t* a, const uint8_t* b) { return bdiff7(a, b) | (a[7] ^ b[7]); }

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

PX_COLD static void add(uint32_t cluster, uint32_t disk, uint32_t len, int sealed, const uint8_t nonce[7], uint64_t vg) {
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
        e->held = 0;
        e->vgen = vg;
        memcpy(e->nonce, nonce, 7);
    }
    spin_unlock_irqrestore(&fr_lock, fl);
}

// A known version that starts at cluster (a copy), with a copy of the key
// (the key may be wiped meanwhile); 0 if none
PX_LATE3 static int lookup_late(uint32_t cluster, fent_t* out, uint8_t key[32]);
// stage 65: the body is lookup_late (.pxl_text3); this stub keeps the old size here
PX_COLD static int lookup(uint32_t cluster, fent_t* out, uint8_t key[32]) {
    PX_FILL(263);
    return lookup_late(cluster, out, key);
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
                              uint32_t disk, uint32_t len, uint32_t base, uint8_t* t, uint64_t gen) {
    uint8_t* end = t + (disk - FCRYPT_TAIL - base);
    memset(end, 0, FCRYPT_TAIL);
    for (int i = 0; i < 4; i++) end[i] = (uint8_t)(len >> (8 * i));
    end[4] = 'P'; end[5] = 'X'; end[6] = 'V'; end[7] = '2';            // stage 59: the version's number
    for (int i = 0; i < 8; i++) end[8 + i] = (uint8_t)(gen >> (8 * i));
    xor_at(key, nonce, first, t, t, disk - 16 - base, base);
    if (len > base) px_poly_update((px_poly_t*)m, t, len - base);
    px_poly_update((px_poly_t*)m, end, FCRYPT_TAIL - 16);
    px_poly_final((px_poly_t*)m, end + FCRYPT_TAIL - 16);
}

// Open a sealed version's end block (read from the disk): its real size,
// or -1 when it is not this version's under this key. Stage 59 end blocks
// say "PXV2" and the version's number after the size (into *gen; 0 for a
// stage 58 one, all zeros there)
PX_COLD static int64_t tail_len(const uint8_t key[32], const fent_t* e, const uint8_t tail[FCRYPT_TAIL], uint64_t* gen) {
    uint8_t b[FCRYPT_TAIL - 16];
    xor_at(key, e->nonce, e->cluster, tail, b, sizeof b, e->disk - FCRYPT_TAIL);
    uint32_t len = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    uint8_t z = 0;
    int v2 = b[4] == 'P' && b[5] == 'X' && b[6] == 'V' && b[7] == '2';
    uint64_t g = 0;
    for (int i = 7; i >= 0; i--) g = (g << 8) | b[8 + i];
    for (uint32_t i = v2 ? 16 : 4; i < sizeof b; i++) z |= b[i];
    crypto_wipe(b, sizeof b);
    if (z || len > e->disk - FCRYPT_TAIL) return -1;
    if (gen) *gen = v2 ? g : 0;
    return len;
}

// Check a sealed version whose contents (as on the disk) were fed to m:
// its end block's tag, and that it says len. 1 if it is untouched
PX_COLD static int tail_ok(fcrypt_mac_t* m, const uint8_t key[32], const fent_t* e, uint32_t len) {
    uint8_t tail[FCRYPT_TAIL], tag[16];
    if (!fat32_read_tail(e->cluster, e->disk, tail)) return 0;
    px_poly_update((px_poly_t*)m, tail, FCRYPT_TAIL - 16);
    px_poly_final((px_poly_t*)m, tag);
    int ok = !crypto_verify16(tag, tail + FCRYPT_TAIL - 16) && tail_len(key, e, tail, NULL) == (int64_t)len;
    crypto_wipe(tag, sizeof tag);
    return ok;
}

PX_COLD static void refused(const fent_t* e) {
    if (e->held) write_serial(PX_STR("[VAULT] read refused: kept closed by the home check (vault accept)\n"));
    else write_serial(PX_STR("[VAULT] read refused: contents changed, or not this key\n"));
}

// --- Stage 61: other cores share the encryption --------------------------------------
//
// XChaCha20 under QEMU runs at about 190 MB/s on one core (stage 56), and
// Poly1305 at about 570: together most of a big save's or read's time in the
// open home. A save or read of 512 KB or more, in kernel memory, is cut in
// 64 KB chunks that idle cores take as well: the core doing it posts the
// job, asks the idle cores with an interrupt (SMP_SVC_CREW: they help from
// smp_serve with interrupts off, so nothing else runs on them meanwhile,
// and leave when no chunk is left), and takes chunks itself.
// Poly1305 is h = (h + m_i) * r over the blocks in order, so it splits too:
// the core that does a chunk also works out the chunk's own h_j from 0, and
// the saving core joins them in order, h = h * r^n_j + h_j (r^4096 for a full
// chunk, made once per job by squaring). The tag is the very same as one
// core's: the format does not change. A save encrypts a chunk and then takes
// h_j over its ciphertext; a read takes h_j over the ciphertext first and
// then decrypts it where it is. The read's last chunk (whose last block runs
// into the end block) stays with the reading core, which joins the rest,
// adds that chunk to the tag itself, checks it and decrypts the chunk, and
// wipes everything decrypted when the tag does not match. One job at a time;
// with one core, or another job running, it all runs on the one core as
// before.

#define CREW_CHUNK (64u * 1024)
#define CREW_MAX 2048                  // chunks: 128 MB
#define CREW_MIN (512u * 1024)
#define CREW_SAVE 1
#define CREW_READ 2
typedef struct {
    uint8_t key[32], nonce[7];
    uint32_t first;
    const uint8_t* in;                 // contiguous: in -> out (may be the same)
    uint8_t* out;
    const uint64_t* phys;              // or pages (each 4 KB, decrypted where they are)
    uint32_t len, n;
    int mode;
    uint64_t r[3];                     // the tag's r
    uint32_t next;                     // the next chunk to take
    uint32_t limit;                    // chunks below this may be taken
    uint32_t users;                    // helpers inside
    int active;
    uint32_t helped;                   // chunks other cores did
    uint32_t joined;                   // chunks joined into the tag (the posting core)
    uint64_t rn[3];                    // r^4096
    uint8_t done[CREW_MAX];
    uint64_t hs[CREW_MAX][3];          // each chunk's h_j
} crew_t;
// On the heap, made at the first shared job, and the rest in .bss.px_late8:
// in px_late7 they moved the home map's variables, and 51 KB in .bss moved the
// cold code (either made encrypted-home stat 4-12% slower under QEMU)
PX_BSS_LATE8 static crew_t* crew_p;
#define crew (*crew_p)
PX_BSS_LATE8 static int crew_busy;
PX_BSS_LATE8 uint64_t fcrypt_crew_jobs, fcrypt_crew_chunks;

PX_LATE static int kaddr(const void* p) { return (uint64_t)p >> 47 == 0x1FFFF; }

// a = a * b mod 2^130 - 5 (limbs of 44, 44, 42 bits, as px_poly_blocks keeps h)
PX_LATE static void pm_mul(uint64_t a[3], const uint64_t b[3]) {
    uint64_t s1 = b[1] * (5 << 2), s2 = b[2] * (5 << 2);
    unsigned __int128 d0 = (unsigned __int128)a[0] * b[0] + (unsigned __int128)a[1] * s2 + (unsigned __int128)a[2] * s1;
    unsigned __int128 d1 = (unsigned __int128)a[0] * b[1] + (unsigned __int128)a[1] * b[0] + (unsigned __int128)a[2] * s2;
    unsigned __int128 d2 = (unsigned __int128)a[0] * b[2] + (unsigned __int128)a[1] * b[1] + (unsigned __int128)a[2] * b[0];
    uint64_t c = (uint64_t)(d0 >> 44), h0 = (uint64_t)d0 & PXP_M44, h1, h2;
    d1 += c; c = (uint64_t)(d1 >> 44); h1 = (uint64_t)d1 & PXP_M44;
    d2 += c; c = (uint64_t)(d2 >> 42); h2 = (uint64_t)d2 & PXP_M42;
    h0 += c * 5; c = h0 >> 44; h0 &= PXP_M44;
    h1 += c;
    a[0] = h0; a[1] = h1; a[2] = h2;
}
// r^k
PX_LATE static void pm_pow(const uint64_t r[3], uint32_t k, uint64_t out[3]) {
    uint64_t x[3] = { r[0], r[1], r[2] };
    out[0] = 1; out[1] = 0; out[2] = 0;
    while (k) {
        if (k & 1) pm_mul(out, x);
        k >>= 1;
        if (k) pm_mul(x, x);
    }
}
// The chunk's h over its whole 16-byte blocks, from 0
PX_LATE static void pm_part(const uint8_t* p, uint32_t n, uint64_t h[3]) {
    px_poly_t t;
    t.r[0] = crew.r[0]; t.r[1] = crew.r[1]; t.r[2] = crew.r[2];
    t.h[0] = h[0]; t.h[1] = h[1]; t.h[2] = h[2];
    px_poly_blocks(&t, p, n, 1ull << 40);
    h[0] = t.h[0]; h[1] = t.h[1]; h[2] = t.h[2];
}

PX_LATE static uint32_t chunk_len(uint32_t i) {
    uint32_t off = i * CREW_CHUNK;
    return crew.len - off < CREW_CHUNK ? crew.len - off : CREW_CHUNK;
}

PX_LATE static void crew_chunk(uint32_t i) {
    uint64_t off = (uint64_t)i * CREW_CHUNK;
    uint32_t n = chunk_len(i);
    uint64_t h[3] = { 0, 0, 0 };
    if (crew.phys) {
        for (uint32_t k = 0; k < n; k += 4096) {
            uint32_t m = n - k < 4096 ? n - k : 4096;
            uint8_t* pg = (uint8_t*)(crew.phys[(off + k) / 4096] + HHDM_OFFSET);
            if (crew.mode == CREW_READ) pm_part(pg, m, h);
            xor_at(crew.key, crew.nonce, crew.first, pg, pg, m, off + k);
            if (crew.mode == CREW_SAVE) pm_part(pg, m, h);
        }
    } else {
        if (crew.mode == CREW_READ) pm_part(crew.in + off, n, h);
        xor_at(crew.key, crew.nonce, crew.first, crew.in + off, crew.out + off, n, off);
        if (crew.mode == CREW_SAVE) pm_part(crew.out + off, n, h);
    }
    crew.hs[i][0] = h[0]; crew.hs[i][1] = h[1]; crew.hs[i][2] = h[2];
    __atomic_store_n(&crew.done[i], 1, __ATOMIC_RELEASE);
}

// A chunk to do: its number, -1 none left
PX_LATE static int crew_take(void) {
    for (;;) {
        if (!__atomic_load_n(&crew.active, __ATOMIC_ACQUIRE)) return -1;
        uint32_t i = __atomic_load_n(&crew.next, __ATOMIC_ACQUIRE);
        if (i >= crew.limit) return -1;
        if (__atomic_compare_exchange_n(&crew.next, &i, i + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return (int)i;
    }
}

// smp_serve on an idle core that was asked (interrupts off)
PX_LATE void fcrypt_crew_help(void) {
    if (!__atomic_load_n(&crew_p, __ATOMIC_ACQUIRE)) return;
    __atomic_add_fetch(&crew.users, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&crew.active, __ATOMIC_SEQ_CST)) {
        for (int i; (i = crew_take()) >= 0;) {
            crew_chunk((uint32_t)i);
            __atomic_add_fetch(&crew.helped, 1, __ATOMIC_RELAXED);
        }
    }
    __atomic_sub_fetch(&crew.users, 1, __ATOMIC_SEQ_CST);
}

// Post a job of len bytes (in -> out, or the pages phys) for the tag m (just
// made: nothing added yet) and ask the idle cores; 1 if it was posted (then
// crew_wait and crew_end), 0: do it alone
PX_LATE static int crew_begin(fcrypt_mac_t* m, const uint8_t key[32], const uint8_t nonce[7], uint32_t first,
                              const uint8_t* in, uint8_t* out, const uint64_t* phys, uint32_t len, int mode) {
    if (len < CREW_MIN || cpus_online < 2 || !smp_percpu_ready) return 0;
    if (!phys && (!kaddr(in) || !kaddr(out))) return 0;   // a program's memory: not in the other cores' page tables
    px_poly_t* p = (px_poly_t*)m;
    if (p->left || p->h[0] || p->h[1] || p->h[2]) return 0;
    uint32_t n = (len + CREW_CHUNK - 1) / CREW_CHUNK;
    if (n > CREW_MAX) return 0;
    struct cpu* me = this_cpu();
    uint64_t idle = 0;
    for (int i = 0; i < cpu_count && i < 64; i++) {
        struct cpu* c = &cpus[i];
        if (c != me && c->online && !__atomic_load_n(&c->current, __ATOMIC_ACQUIRE)) idle |= 1ull << i;
    }
    if (!idle) return 0;
    int z = 0;
    if (!__atomic_compare_exchange_n(&crew_busy, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
    if (!crew_p) {
        crew_t* c = (crew_t*)kmalloc(sizeof *c);
        if (!c) { __atomic_store_n(&crew_busy, 0, __ATOMIC_RELEASE); return 0; }
        memset(c, 0, sizeof *c);
        __atomic_store_n(&crew_p, c, __ATOMIC_RELEASE);
    }
    px_chacha_ready();
    memcpy(crew.key, key, 32);
    memcpy(crew.nonce, nonce, 7);
    crew.first = first;
    crew.in = in; crew.out = out; crew.phys = phys;
    crew.len = len; crew.n = n; crew.mode = mode;
    crew.r[0] = p->r[0]; crew.r[1] = p->r[1]; crew.r[2] = p->r[2];
    memset(crew.done, 0, n);
    crew.helped = 0;
    crew.joined = 0;
    __atomic_store_n(&crew.next, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&crew.limit, mode == CREW_READ ? n - 1 : n, __ATOMIC_RELAXED);
    __atomic_store_n(&crew.active, 1, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 64; i++) {
        if (!(idle & (1ull << i))) continue;
        __atomic_fetch_or(&cpus[i].svc_req, SMP_SVC_CREW, __ATOMIC_RELEASE);
        lapic_send_ipi(cpus[i].lapic_id, LAPIC_RESCHED_VECTOR);
    }
    pm_pow(crew.r, CREW_CHUNK / 16, crew.rn);   // meanwhile
    fcrypt_crew_jobs++;
    return 1;
}

// Every chunk below upto bytes done (this core takes chunks meanwhile) and
// joined into the tag m, in order
PX_LATE static void crew_wait(fcrypt_mac_t* m, uint32_t upto) {
    px_poly_t* p = (px_poly_t*)m;
    uint32_t need = upto >= crew.len ? crew.limit : upto / CREW_CHUNK;
    if (need > crew.limit) need = crew.limit;
    while (crew.joined < need) {
        uint32_t j = crew.joined;
        if (!__atomic_load_n(&crew.done[j], __ATOMIC_ACQUIRE)) {
            int i = crew_take();
            if (i >= 0) crew_chunk((uint32_t)i);
            else __asm__ volatile("pause");
            continue;
        }
        uint32_t n = chunk_len(j);
        if (n == CREW_CHUNK) pm_mul(p->h, crew.rn);
        else { uint64_t rk[3]; pm_pow(crew.r, n / 16, rk); pm_mul(p->h, rk); }
        p->h[0] += crew.hs[j][0]; p->h[1] += crew.hs[j][1]; p->h[2] += crew.hs[j][2];
        crew.joined = j + 1;
    }
}

PX_LATE static void crew_end(void) {
    __atomic_store_n(&crew.active, 0, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&crew.users, __ATOMIC_SEQ_CST)) __asm__ volatile("pause");
    fcrypt_crew_chunks += crew.helped;
    crypto_wipe(crew.key, sizeof crew.key);
    crypto_wipe(crew.r, sizeof crew.r);
    crew.in = NULL; crew.out = NULL; crew.phys = NULL;
    __atomic_store_n(&crew_busy, 0, __ATOMIC_RELEASE);
}

// The save path (fat32.c): the first len bytes (a multiple of 16) in -> out
// and into the tag m, shared when it pays; then fcrypt_crew_wait before each
// piece goes out (its bytes are then encrypted and in the tag) and
// fcrypt_crew_end after
PX_LATE int fcrypt_crew_save(fcrypt_mac_t* m, const uint8_t key[32], const uint8_t nonce[7], uint32_t first,
                             const uint8_t* in, uint8_t* out, uint32_t len) {
    if (len % 16) return 0;
    return crew_begin(m, key, nonce, first, in, out, NULL, len, CREW_SAVE);
}
PX_LATE void fcrypt_crew_wait(fcrypt_mac_t* m, uint32_t upto) { crew_wait(m, upto); }
PX_LATE void fcrypt_crew_end(void) { crew_end(); }

// Decrypt buf (the first len bytes of the file at first, as read from the
// disk) if it is a known version: 1 done, 0 not one of ours, -1 refused
// (sealed and changed, or read with the wrong size)
PX_LATE static int open_buf_late(uint32_t first, uint32_t len, uint8_t* buf) {
    fent_t e;
    uint8_t key[32];
    if (!lookup(first, &e, key)) return 0;
    int r = 1, opened = 0;
    if (e.sealed) {
        fcrypt_mac_t m;
        fcrypt_mac_init(&m, key, e.nonce, first);
        // Stage 61: idle cores take chunks (their part of the tag, then decrypted);
        // the last one stays here
        int shared = !(e.bad || e.held || e.len != len) && crew_begin(&m, key, e.nonce, first, buf, buf, NULL, len, CREW_READ);
        if (shared) {
            uint32_t last = (crew.n - 1) * CREW_CHUNK;
            crew_wait(&m, len);
            crew_end();
            px_poly_update((px_poly_t*)&m, buf + last, len - last);
            xor_at(key, e.nonce, first, buf + last, buf + last, len - last, last);
            opened = 1;
        } else {
            px_poly_update((px_poly_t*)&m, buf, len);
        }
        if (e.bad || e.held || e.len != len || !tail_ok(&m, key, &e, len)) r = -1;
        crypto_wipe(&m, sizeof m);
        if (r < 0 && opened) crypto_wipe(buf, len);
    } else if (e.disk != len) {
        r = 0;                         // not this version's size: leave it
    }
    if (r > 0 && !opened) xor_at(key, e.nonce, first, buf, buf, len, 0);
    else if (r < 0) refused(&e);
    crypto_wipe(key, sizeof key);
    return r;
}
// stage 61: the body is open_buf_late (.pxl_text); this stub keeps the old size here
PX_COLD int fcrypt_open_buf(uint32_t first, uint32_t len, uint8_t* buf) {
    PX_FILL(281);
    return open_buf_late(first, len, buf);
}

// The same for a file read into pages (the file cache)
PX_LATE static int open_pages_late(uint32_t first, uint32_t len, const uint64_t* phys) {
    fent_t e;
    uint8_t key[32];
    if (!lookup(first, &e, key)) return 0;
    int r = 1, opened = 0;
    if (e.sealed) {
        fcrypt_mac_t m;
        fcrypt_mac_init(&m, key, e.nonce, first);
        int shared = !(e.bad || e.held || e.len != len) && crew_begin(&m, key, e.nonce, first, NULL, NULL, phys, len, CREW_READ);
        uint32_t from = 0;
        if (shared) {                  // stage 61: all but the last chunk on several cores
            from = (crew.n - 1) * (CREW_CHUNK / 4096);
            crew_wait(&m, len);
            crew_end();
            opened = 1;
        }
        for (uint32_t i = from; (uint64_t)i * 4096 < len; i++) {
            uint32_t n = len - i * 4096 < 4096 ? len - i * 4096 : 4096;
            uint8_t* pg = (uint8_t*)(phys[i] + HHDM_OFFSET);
            px_poly_update((px_poly_t*)&m, pg, n);
            if (shared) xor_at(key, e.nonce, first, pg, pg, n, (uint64_t)i * 4096);
        }
        if (e.bad || e.held || e.len != len || !tail_ok(&m, key, &e, len)) r = -1;
        crypto_wipe(&m, sizeof m);
        if (r < 0 && opened)
            for (uint32_t i = 0; (uint64_t)i * 4096 < len; i++) crypto_wipe((uint8_t*)(phys[i] + HHDM_OFFSET), 4096);
    } else if (e.disk != len) {
        r = 0;
    }
    if (r > 0 && !opened) {
        for (uint32_t i = 0; (uint64_t)i * 4096 < len; i++) {
            uint32_t n = len - i * 4096 < 4096 ? len - i * 4096 : 4096;
            uint8_t* pg = (uint8_t*)(phys[i] + HHDM_OFFSET);
            xor_at(key, e.nonce, first, pg, pg, n, (uint64_t)i * 4096);
        }
    } else if (r < 0) {
        refused(&e);
    }
    crypto_wipe(key, sizeof key);
    return r;
}
// stage 61: the body is open_pages_late (.pxl_text); this stub keeps the old size here
PX_COLD int fcrypt_open_pages(uint32_t first, uint32_t len, const uint64_t* phys) {
    PX_FILL(439);
    return open_pages_late(first, len, phys);
}

PX_BSS_LATE7 static uint64_t hgen;    // stage 59: the open home's last version number

PX_COLD int fcrypt_begin(uint32_t first, uint32_t disk, uint32_t len, uint8_t nonce[7], uint8_t key[32], uint64_t* gen) {
    random_bytes(nonce, 7);
    *gen = __atomic_add_fetch(&hgen, 1, __ATOMIC_RELAXED);
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    int ok = fkey_ok;
    memcpy(key, fkey, 32);
    spin_unlock_irqrestore(&fr_lock, fl);
    if (ok) add(first, disk, len, 1, nonce, *gen);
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

PX_LATE3 static int path_late(const char* path);
// stage 65: the body is path_late (.pxl_text3); this stub keeps the old size here
PX_COLD int fcrypt_path(const char* path) {
    PX_FILL(354);
    return path_late(path);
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

// (fr_lock held) the name keys from fkey; stage 59: made before the login
// scan, which reads the names with them before lookups use them
PX_COLD static void name_keys_make(void) {
    static const char m[] __attribute__((section(".rodata.px"))) = "proxima name tag v1";
    static const char e[] __attribute__((section(".rodata.px"))) = "proxima name key v1";
    crypto_blake2b_keyed(nmac, 32, fkey, 32, (const uint8_t*)m, sizeof m - 1);
    crypto_blake2b_keyed(nenc, 32, fkey, 32, (const uint8_t*)e, sizeof e - 1);
}

PX_LATE3 static void names_on_late(void);
// stage 65: the body is names_on_late (.pxl_text3); this stub keeps the old size here
PX_COLD static void names_on(void) {
    PX_FILL(95);
    names_on_late();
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

PX_COLD static int name_enc_v1(uint32_t dir, const char* s, int len, char* out) {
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
PX_COLD static int looks_v1(const char* s, int n) {
    uint32_t bytes = (uint32_t)n * 5 / 8;
    if (n < 52 || bytes % 16 || bytes > 16 + FCRYPT_NAME_MAX || (bytes * 8 + 4) / 5 != (uint32_t)n) return 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '2' && c <= '7'))) return 0;
    }
    return 1;
}

// --- Stage 60: short stored names --------------------------------------------------
//
// Stage 58's stored names were base32 of a 16-byte tag and the name padded
// to 16 bytes: 52 characters for a short name, 5 directory slots (4 long-
// name parts of 13 and the 8.3 entry), 7 from 17 bytes on. Lookups, creates
// and deletes in the home read and write all of them. A long-name part
// holds 13 UTF-16 units, and a unit can carry far more than base32's 5 bits
// as long as no case folding touches it: here each unit is one of 16384 CJK
// ideographs (U+4E00 + 14 bits, no case in any upper-case table). The stored
// name is tag (8 bytes) | ciphertext, the name padded with zeros to just fill
// whole parts: 13 units = 182 bits = 22 bytes, so a name of up to 14 bytes
// takes one long-name part (2 slots in all), up to 37 bytes two, ... 128
// bytes six. The tag is BLAKE2b-64 keyed with the name key over the folder's
// first cluster and the padded name (a folder holds far fewer than 2^32
// names, so two names sharing a tag, the one case where the SIV nonce
// repeats, is not to be expected); ciphertext = XChaCha20 with the name key,
// nonce "PXN2" | tag. The 8.3 alias comes from the tag (8 base32
// characters), so every stored name gets ~1 and no alias numbers pile up.
// Stage 58 names still open, and are found by a second search in a home that
// has them (fcrypt_v1names).

#define N2_BASE 0x4E00u
PX_COLD static uint32_t n2_cap(int k) { return (uint32_t)(182 * k) / 8; }
PX_COLD static int n2_parts(int len) {
    for (int k = 1; k <= 6; k++) if ((int)n2_cap(k) - 8 >= len) return k;
    return 0;
}
_Static_assert(FCRYPT_NAME_MAX == 136 - 8, "six long-name parts hold FCRYPT_NAME_MAX");

PX_COLD static void name_tag2(const uint8_t mk[32], uint32_t dir, const uint8_t* p, uint32_t n, uint8_t tag[8]) {
    crypto_blake2b_ctx c;
    uint8_t d[4] = { (uint8_t)dir, (uint8_t)(dir >> 8), (uint8_t)(dir >> 16), (uint8_t)(dir >> 24) };
    crypto_blake2b_keyed_init(&c, 8, mk, 32);
    crypto_blake2b_update(&c, d, 4);
    crypto_blake2b_update(&c, p, n);
    crypto_blake2b_final(&c, tag);
}
PX_COLD static void name_nonce2(const uint8_t tag[8], uint8_t n[24]) {
    memset(n, 0, 24);
    n[0] = 'P'; n[1] = 'X'; n[2] = 'N'; n[3] = '2';
    memcpy(n + 4, tag, 8);
}

// The units of a stage 60 stored name in UTF-8 (s, n bytes): their count, or
// 0 when s is not one
PX_COLD static int v2_units(const char* s, int n, uint16_t* u) {
    if (n < 39 || n > 6 * 39 || n % 39) return 0;
    int m = 0;
    for (int i = 0; i < n; i += 3) {
        uint8_t a = (uint8_t)s[i], b = (uint8_t)s[i + 1], c = (uint8_t)s[i + 2];
        if ((a & 0xF0) != 0xE0 || (b & 0xC0) != 0x80 || (c & 0xC0) != 0x80) return 0;
        uint32_t v = ((uint32_t)(a & 15) << 12) | ((uint32_t)(b & 63) << 6) | (c & 63);
        if (v < N2_BASE || v >= N2_BASE + 16384) return 0;
        u[m++] = (uint16_t)v;
    }
    return m;
}
PX_COLD static int v2_units_ok(const uint16_t* u, int m) {
    if (m < 13 || m > 78 || m % 13) return 0;
    for (int i = 0; i < m; i++) if (u[i] < N2_BASE || u[i] >= N2_BASE + 16384) return 0;
    return 1;
}
// m units into bytes (out: n2_cap(m / 13) of them); 0 when the bits left over are not zero
PX_COLD static int v2_bytes(const uint16_t* u, int m, uint8_t* out) {
    uint32_t want = n2_cap(m / 13), o = 0, bits = 0;
    uint64_t acc = 0;
    for (int i = 0; i < m; i++) {
        acc = (acc << 14) | (uint32_t)(u[i] - N2_BASE);
        bits += 14;
        while (bits >= 8 && o < want) { out[o++] = (uint8_t)(acc >> (bits - 8)); bits -= 8; }
        acc &= (1ull << bits) - 1;
    }
    return o == want && !acc;
}

PX_COLD int fcrypt_name_enc(uint32_t dir, const char* s, int len, char* out) {
    int k = n2_parts(len);
    if (len < 1 || !k) return -1;
    uint8_t mk[32], ek[32], b[136], nn[24];
    if (!name_keys(mk, ek)) return -1;
    uint32_t cap = n2_cap(k), pl = cap - 8;
    memset(b, 0, sizeof b);
    memcpy(b + 8, s, (uint32_t)len);
    name_tag2(mk, dir, b + 8, pl, b);
    name_nonce2(b, nn);
    crypto_chacha20_x(b + 8, b + 8, pl, ek, nn, 0);
    uint64_t acc = 0;
    uint32_t bits = 0, o = 0, i = 0;
    for (int unit = 0; unit < 13 * k; unit++) {
        while (bits < 14) { acc = (acc << 8) | (i < cap ? b[i] : 0); i++; bits += 8; }
        uint32_t v = N2_BASE + (uint32_t)((acc >> (bits - 14)) & 0x3FFF);
        bits -= 14;
        acc &= (1ull << bits) - 1;
        out[o++] = (char)(0xE0 | (v >> 12));
        out[o++] = (char)(0x80 | ((v >> 6) & 63));
        out[o++] = (char)(0x80 | (v & 63));
    }
    out[o] = 0;
    crypto_wipe(mk, sizeof mk);
    crypto_wipe(ek, sizeof ek);
    crypto_wipe(b, sizeof b);
    return (int)o;
}

PX_COLD static int name_dec_v2(const uint8_t mk[32], const uint8_t ek[32], uint32_t dir,
                               const uint16_t* u, int m, char* out, int cap) {
    if (!v2_units_ok(u, m)) return 0;
    uint8_t b[136], nn[24], tag[8];
    if (!v2_bytes(u, m, b)) return 0;
    uint32_t pl = n2_cap(m / 13) - 8;
    name_nonce2(b, nn);
    crypto_chacha20_x(b + 8, b + 8, pl, ek, nn, 0);
    name_tag2(mk, dir, b + 8, pl, tag);
    uint8_t z = 0;
    for (int i = 0; i < 8; i++) z |= tag[i] ^ b[i];
    int ok = !z;
    uint32_t len = pl;
    while (len && !b[8 + len - 1]) len--;
    for (uint32_t i = 0; ok && i < len; i++) if (!b[8 + i] || b[8 + i] == '/') ok = 0;
    // the shortest parts that hold it (else the same name could be stored two ways)
    if (ok && len && (int)len < cap && n2_parts((int)len) == m / 13) {
        memcpy(out, b + 8, len);
        out[len] = 0;
    } else {
        ok = 0;
    }
    crypto_wipe(b, sizeof b);
    return ok ? (int)len : 0;
}

PX_COLD static int name_dec_v1(const uint8_t mk[32], const uint8_t ek[32], uint32_t dir,
                               const char* s, int n, char* out, int cap);
PX_COLD static int name_dec_with(const uint8_t mk[32], const uint8_t ek[32], uint32_t dir,
                                 const char* s, int n, char* out, int cap) {
    uint16_t u[78];
    int m = v2_units(s, n, u);
    if (m) return name_dec_v2(mk, ek, dir, u, m, out, cap);
    return name_dec_v1(mk, ek, dir, s, n, out, cap);
}

// The 8.3 alias of a stage 60 stored name: 8 base32 characters of its tag
PX_COLD static void v2_basis(fat_name_t* nm) {
    if (!v2_units_ok(nm->u, nm->n)) return;
    uint64_t v = 0;                                  // the tag's first 42 bits: its first 3 units
    for (int i = 0; i < 3; i++) v = (v << 14) | (uint32_t)(nm->u[i] - N2_BASE);
    for (int i = 0; i < 8; i++) nm->basis[i] = (uint8_t)b32((uint32_t)(v >> (37 - 5 * i)) & 31);
    nm->blen = 8;
    for (int i = 0; i < 3; i++) nm->bext[i] = ' ';
}

PX_COLD int fcrypt_name_looks_stored(const char* s, int n) {
    uint16_t u[78];
    return looks_v1(s, n) || v2_units(s, n, u) != 0;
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
    v2_basis(out);
    ec_put(dir, s, len, out);
    return 1;
}

// Stage 60: the stage 58 stored name of s, for the second search in a home
// that still has such names (not remembered: the cache keeps the new form)
PX_BSS_LATE7M int fcrypt_v1names;
PX_COLD int fcrypt_name_stored_v1(uint32_t dir, const char* s, int len, fat_name_t* out) {
    if (len < 1 || len > FCRYPT_NAME_MAX || !fat_name_parse(s, len, out)) return 0;
    char enc[240];
    int el = name_enc_v1(dir, s, len, enc);
    return el > 0 && fat_name_parse(enc, el, out);
}

PX_COLD static int name_dec_v1(const uint8_t mk[32], const uint8_t ek[32], uint32_t dir,
                               const char* s, int n, char* out, int cap) {
    uint32_t bytes = (uint32_t)n * 5 / 8;
    if (n < 52 || bytes % 16 || bytes > 16 + FCRYPT_NAME_MAX || (bytes * 8 + 4) / 5 != (uint32_t)n) return 0;
    uint8_t b[16 + FCRYPT_NAME_MAX], nn[24], tag[16];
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
    crypto_wipe(b, sizeof b);
    return ok ? (int)len : 0;
}

PX_COLD int fcrypt_name_dec(uint32_t dir, const char* s, int n, char* out, int cap) {
    uint8_t mk[32], ek[32];
    if (!name_keys(mk, ek)) return 0;
    int r = name_dec_with(mk, ek, dir, s, n, out, cap);
    crypto_wipe(mk, sizeof mk);
    crypto_wipe(ek, sizeof ek);
    return r;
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
        uint64_t g = 0;
        int64_t len = fat32_read_tail(e.cluster, e.disk, tail) ? tail_len(key, &e, tail, &g) : -1;
        crypto_wipe(key, sizeof key);
        fl = spin_lock_irqsave(&fr_lock);
        fent_t* f = find_locked(e.cluster, 0);
        if (f && f->gen == e.gen) {
            if (len < 0) { f->bad = 1; bad++; }
            else { f->len = (uint32_t)len; f->vgen = g; }
        }
        spin_unlock_irqrestore(&fr_lock, fl);
    }
    return bad;
}

// --- Stage 59: the home's map -----------------------------------------------------
//
// The end blocks say whether each file is untouched; the map says whether
// the home as a whole is: which names it has in which folders, and which
// version of each. It is one file outside the home, /SYSTEM/<user>.VLT,
// XChaCha20-Poly1305 under a key made from the home key: "PXHM", a version
// byte, three zeros, the 24-byte nonce, the 16-byte tag, then encrypted:
// the last version number, a flag word (bit 0: the session ended with a
// logout), the count, and the records (mrec_t, 88 bytes each, sorted by
// nothing). Every save in the home has a number one more than the one
// before (hgen, in the end block, so it can't be changed without the key);
// the map keeps, for each stored name (by its 16-byte tag, which already
// binds the folder), the version it pointed at.
//
// While the home is open the map lives in memory, changed by every save,
// delete, rename and new or removed folder in it (cold hooks in fat32.c),
// and is written once changes pause (core 0's idle loop: the disk is
// synced first, so the map never names a version the disk may lose) and at
// logout. At login the home's entries (the login scan reads every end block
// already) are held against it:
// - a name the map has that is gone: deleted while away (or in the last
//   moments before a power cut, when the session did not end with logout)
// - a name pointing at another version whose number is not newer than the
//   map's: an older version put back, or another file's contents: kept
//   closed (refused like a changed file) until the user saves over it,
//   deletes it or says `vault accept`
// - a file the map does not have, with an old number: put back from
//   before; kept closed. Two entries on one first cluster: a copy; both closed
// - a folder whose name points at another folder: reported
// Newer numbers are saves after the last map write (a power cut): taken as
// they are. What the map can't see is the whole disk put back with its map
// (that needs a counter the disk can't hold, docs/SECURITY_PLAN.md).
// The cost while the home is open: a hash lookup per change in it, and a
// map write (a sync and one small save) at most once a second after a pause.

#define MK_FILE 1
#define MK_DIR  2
#define MK_SEEN 0x40              // at login: an entry on the disk has this record
#define MK_HELD 0x80              // kept closed (file)
#define MNAME 47
typedef struct {
    uint8_t tag[16];              // the stored name's tag (binds folder and name)
    uint32_t dir;                 // the folder it is in (first cluster)
    uint32_t cluster;             // file: its first cluster (0: empty); folder: its own
    uint64_t gen;                 // file: the version's number (0: before stage 59, or empty)
    uint8_t nonce[7];             // file: the version's random value
    uint8_t kind;                 // MK_FILE / MK_DIR, with MK_HELD
    uint8_t nlen;
    char name[MNAME];             // the plain name (cut), for the report
} mrec_t;
_Static_assert(sizeof(mrec_t) == 88, "mrec_t is the map file's record");

#define MAP_HDR 48                // "PXHM" 1 0 0 0, nonce 24, tag 16, then 4 more to 8-align: hgen at 48
#define MAP_PLAIN_HDR 16          // hgen 8, flags 4, count 4

PX_BSS_LATE7M static mrec_t* mtab;            // open addressing by tag, backward-shift deletes
PX_BSS_LATE7M static uint32_t mcap, mcount;
PX_BSS_LATE7M static uint32_t* dtab;          // the home's folders (first clusters), the same way
PX_BSS_LATE7M static uint32_t dcap, dcount;
PX_BSS_LATE7 static spinlock_t map_lock;
PX_BSS_LATE7 static int map_on;              // the map of the open home is in memory
PX_BSS_LATE7M int fcrypt_map_due;             // changed since it was written (core 0's idle loop)
PX_BSS_LATE7 static uint64_t map_changed_ms, map_saved_ms;
PX_BSS_LATE7M static int map_busy;
PX_BSS_LATE7K static uint8_t hmap_key[32];
PX_BSS_LATE7K static char mpath[48];          // "/SYSTEM/<user>.VLT"
PX_BSS_LATE7M static uint32_t chk_missing, chk_older, chk_held, chk_dirs, chk_moved, chk_new;
PX_BSS_LATE7M static int chk_state;           // 0 no map yet, 1 read, 2 did not open, 3 none to check

PX_COLD static uint32_t th(const uint8_t tag[16], uint32_t cap) {
    uint32_t h = (uint32_t)tag[0] | (uint32_t)tag[1] << 8 | (uint32_t)tag[2] << 16 | (uint32_t)tag[3] << 24;
    return (h ^ (h >> 13)) & (cap - 1);
}
PX_COLD static uint32_t ch(uint32_t c, uint32_t cap) {
    uint32_t h = c * 0x9E3779B1u;
    return (h ^ (h >> 15)) & (cap - 1);
}
PX_COLD static int tag_eq(const uint8_t* a, const uint8_t* b) {
    uint8_t z = 0;
    for (int i = 0; i < 16; i++) z |= a[i] ^ b[i];
    return !z;
}
PX_COLD static int rec_used(const mrec_t* r) { return r->kind != 0; }

// (map_lock held) the record for tag, or the free slot where it would go
PX_COLD static mrec_t* m_find(const uint8_t tag[16]) {
    if (!mcap) return NULL;
    for (uint32_t i = th(tag, mcap), k = 0; k < mcap; k++, i = (i + 1) & (mcap - 1))
        if (!rec_used(&mtab[i]) || tag_eq(mtab[i].tag, tag)) return &mtab[i];
    return NULL;
}
PX_COLD static int m_grow(void) {
    uint32_t cap = mcap ? mcap * 2 : 256;
    if (cap > (1u << 20)) return 0;
    mrec_t* t = (mrec_t*)kmalloc(cap * sizeof(mrec_t));
    if (!t) return 0;
    memset(t, 0, cap * sizeof(mrec_t));
    mrec_t* old = mtab;
    uint32_t oc = mcap;
    mtab = t; mcap = cap;
    for (uint32_t i = 0; i < oc; i++) if (rec_used(&old[i])) *m_find(old[i].tag) = old[i];
    if (old) { crypto_wipe(old, oc * sizeof(mrec_t)); kfree(old); }
    return 1;
}
PX_COLD static mrec_t* m_put(const mrec_t* r) {
    if ((mcount + 1) * 4 > mcap * 3 && !m_grow()) return NULL;
    mrec_t* s = m_find(r->tag);
    if (!s) return NULL;
    if (!rec_used(s)) mcount++;
    *s = *r;
    return s;
}
PX_COLD static void m_del(mrec_t* s) {
    uint32_t i = (uint32_t)(s - mtab);
    memset(s, 0, sizeof *s);
    mcount--;
    // Backward shift: the records after it in its run move up when they may
    for (uint32_t j = (i + 1) & (mcap - 1); rec_used(&mtab[j]); j = (j + 1) & (mcap - 1)) {
        uint32_t h = th(mtab[j].tag, mcap);
        if (((j - h) & (mcap - 1)) >= ((j - i) & (mcap - 1))) {
            mtab[i] = mtab[j];
            memset(&mtab[j], 0, sizeof mtab[j]);
            i = j;
        }
    }
}
PX_COLD static int d_has(uint32_t c) {
    if (!dcap || c < 2) return 0;
    for (uint32_t i = ch(c, dcap), k = 0; k < dcap && dtab[i]; k++, i = (i + 1) & (dcap - 1))
        if (dtab[i] == c) return 1;
    return 0;
}
PX_COLD static void d_add(uint32_t c) {
    if (c < 2 || d_has(c)) return;
    if ((dcount + 1) * 2 > dcap) {
        uint32_t cap = dcap ? dcap * 2 : 64;
        uint32_t* t = (uint32_t*)kmalloc(cap * 4);
        if (!t) return;
        memset(t, 0, cap * 4);
        uint32_t* old = dtab, oc = dcap;
        dtab = t; dcap = cap; dcount = 0;
        for (uint32_t i = 0; i < oc; i++) if (old[i]) d_add(old[i]);
        if (old) kfree(old);
    }
    uint32_t i = ch(c, dcap);
    while (dtab[i]) i = (i + 1) & (dcap - 1);
    dtab[i] = c;
    dcount++;
}
PX_COLD static void d_del(uint32_t c) {
    if (!dcap) return;
    uint32_t i = ch(c, dcap);
    while (dtab[i] && dtab[i] != c) i = (i + 1) & (dcap - 1);
    if (!dtab[i]) return;
    dtab[i] = 0;
    dcount--;
    for (uint32_t j = (i + 1) & (dcap - 1); dtab[j]; j = (j + 1) & (dcap - 1)) {
        uint32_t h = ch(dtab[j], dcap);
        if (((j - h) & (dcap - 1)) >= ((j - i) & (dcap - 1))) { dtab[i] = dtab[j]; dtab[j] = 0; i = j; }
    }
}

// The 16-byte tag of a stored name (base32, at least 52 characters), 1 if
// it has that shape
PX_COLD static int b32v(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a');
    if (c >= '2' && c <= '7') return (int)(c - '2') + 26;
    return -1;
}
PX_COLD static int tag_of_units(const uint16_t* u, int n, uint8_t tag[16]) {
    if (v2_units_ok(u, n)) {                         // stage 60: an 8-byte tag (then zeros)
        uint8_t b[22];
        uint64_t acc = 0;
        uint32_t bits = 0, o = 0;
        for (int i = 0; i < 13 && o < 8; i++) {
            acc = (acc << 14) | (uint32_t)(u[i] - N2_BASE);
            bits += 14;
            while (bits >= 8 && o < 8) { b[o++] = (uint8_t)(acc >> (bits - 8)); bits -= 8; }
            acc &= (1ull << bits) - 1;
        }
        memset(tag, 0, 16);
        memcpy(tag, b, 8);
        return 1;
    }
    if (n < 52) return 0;
    uint32_t acc = 0, bits = 0, o = 0;
    for (int i = 0; i < n; i++) {
        int v = b32v(u[i]);
        if (v < 0) return 0;
        if (o < 16) {
            acc = (acc << 5) | (uint32_t)v;
            bits += 5;
            if (bits >= 8) { tag[o++] = (uint8_t)(acc >> (bits - 8)); bits -= 8; }
        }
    }
    return o == 16;
}
PX_COLD static int tag_of_str(const char* s, int n, uint8_t tag[16]) {
    uint16_t u[78];
    int m = v2_units(s, n, u);
    if (m) return tag_of_units(u, m, tag);
    if (n < 52) return 0;
    for (int i = 0; i < 52; i++) u[i] = (uint8_t)s[i];
    for (int i = 52; i < n; i++) if (b32v((uint8_t)s[i]) < 0) return 0;
    return tag_of_units(u, 52, tag);
}

PX_COLD static void map_touch(void) {
    map_changed_ms = sched_now_ms();
    __atomic_store_n(&fcrypt_map_due, 1, __ATOMIC_RELEASE);
}

// A record for the entry d whose stored name is nm in folder dir
PX_COLD static int rec_make(uint32_t dir, const fat_name_t* nm, const fat32_dirent_t* d, const char* path, mrec_t* r) {
    memset(r, 0, sizeof *r);
    if (!tag_of_units(nm->u, nm->n, r->tag)) return 0;
    r->dir = dir;
    r->cluster = ((uint32_t)d->fst_clus_hi << 16) | d->fst_clus_lo;
    if (d->attr & 0x10) {
        r->kind = MK_DIR;
    } else {
        r->kind = MK_FILE;
        if (fcrypt_entry_nonce(d, r->nonce) && r->cluster >= 2) {
            fent_t e;
            if (lookup(r->cluster, &e, NULL)) r->gen = e.vgen;
        }
    }
    // Stage 60: the plain name is the path's last part (stage 59 opened the
    // stored name again here: most of what the map cost a create)
    int e = 0, b = 0;
    if (path) { while (path[e]) e++; b = e; while (b > 0 && path[b - 1] != '/') b--; }
    int pl = e - b > MNAME ? MNAME : e - b;
    if (pl > 0) memcpy(r->name, path + b, (size_t)pl);
    r->nlen = (uint8_t)(pl > 0 ? pl : 0);
    return 1;
}

// fat32.c, after an entry in the open home was added or rewritten (a save,
// a new folder, a rename's new name)
PX_COLD void fcrypt_map_put(uint32_t dir, const fat_name_t* nm, const fat32_dirent_t* d, const char* path) {
    if (!__atomic_load_n(&map_on, __ATOMIC_ACQUIRE)) return;
    uint64_t fl = spin_lock_irqsave(&map_lock);
    int in = map_on && d_has(dir);
    spin_unlock_irqrestore(&map_lock, fl);
    mrec_t r;
    if (!in || !rec_make(dir, nm, d, path, &r)) return;
    fl = spin_lock_irqsave(&map_lock);
    if (map_on) {
        mrec_t* s = m_find(r.tag);
        if (s && rec_used(s) && (s->kind & 3) == MK_DIR && s->cluster != r.cluster) d_del(s->cluster);
        if (m_put(&r) && r.kind == MK_DIR) d_add(r.cluster);
        map_touch();
    }
    spin_unlock_irqrestore(&map_lock, fl);
    crypto_wipe(&r, sizeof r);
}

// fat32.c, as an entry in the open home goes (delete, rmdir, a rename's old name)
PX_COLD void fcrypt_map_drop(uint32_t dir, const fat_name_t* nm) {
    if (!__atomic_load_n(&map_on, __ATOMIC_ACQUIRE)) return;
    uint8_t tag[16];
    if (!tag_of_units(nm->u, nm->n, tag)) return;
    uint64_t fl = spin_lock_irqsave(&map_lock);
    if (map_on && d_has(dir)) {
        mrec_t* s = m_find(tag);
        if (s && rec_used(s) && s->dir == dir) {
            if ((s->kind & 3) == MK_DIR) d_del(s->cluster);
            m_del(s);
            map_touch();
        }
    }
    spin_unlock_irqrestore(&map_lock, fl);
}

// --- Stage 62: a whole disk put back ------------------------------------------------
//
// The map (stage 59) finds files put back one by one, but a copy of the whole
// disk put back carries an old map that agrees with its old files. A counter
// in the TPM (it only goes up, and lives in the chip, not on the disk) tells
// the copy from the disk this machine last used: /SYSTEM/HOMES.ST holds the
// counter's value as of its last write ("epoch") and, for each user, the tags
// of their last two maps, under a MAC from the machine key. The counter goes
// up by one at each login and logout: the file with the new value first
// (flushed), then the counter. At login the file must carry the counter's
// value (or one more: a power cut between the two), and the user's map one of
// the two tags. Otherwise every file in the home is kept closed until
// `vault accept`. With no TPM nothing here runs (the file is never made).
#define HST_MAX 32
#define HST_HDR 24                // "PXHS" 1 0 0 0, count 4, flags 4, epoch 8
#define HS_ALL 1                  // the record was lost: a user with no entry is held too
#define SE_ROLLED 1               // a put-back copy was found: hold this home at its next login
typedef struct { uint8_t id[16], a[16], b[16]; uint32_t flags; } sent_t;
typedef struct {
    uint64_t epoch, T;            // epoch: as read from the file; T: the counter now
    uint32_t n, hflags;
    sent_t e[HST_MAX];
    uint8_t me[16], pw[32];       // this session's user; the counter's auth value
} hst_t;
#define HST_BYTES (HST_HDR + HST_MAX * (uint32_t)sizeof(sent_t) + 32)
PX_BSS_LATE9 static spinlock_t hst_lock;
PX_BSS_LATE9 static hst_t* hst;   // non-NULL: the counter guards this session's home
PX_BSS_LATE9 static int hst_busy, hst_dirty, hst_bump_due, hst_close_due;
PX_BSS_LATE9 static int hst_roll; // what this login found: 0 fine, 1 older copy, 2 map swapped or gone, 3 record gone, 4 record changed, 5 counter removed
PX_BSS_LATE9 static int hst_seen; // the same, for `vault` (until vault accept)

PX_LATE2 static int hdiff16(const uint8_t* a, const uint8_t* b) { uint8_t z = 0; for (int i = 0; i < 16; i++) z |= a[i] ^ b[i]; return z; }
PX_LATE2 static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

PX_LATE2 static int hst_mac(const uint8_t* p, uint32_t n, uint8_t out[32]) {
    uint8_t k[32];
    if (!app_machine_kdf(PX_STRL2("proxima homes state v1"), NULL, 0, k)) return 0;
    crypto_blake2b_keyed(out, 32, k, 32, p, n);
    crypto_wipe(k, sizeof k);
    return 1;
}

PX_LATE2 static void hst_id(const char* user, uint8_t id[16]) {
    uint8_t o[32];
    uint32_t n = 0;
    while (user[n] && n < 64) n++;
    app_machine_kdf(PX_STRL2("proxima homes name"), (const uint8_t*)user, n, o);
    memcpy(id, o, 16);
    crypto_wipe(o, sizeof o);
}

// 1 read and its MAC fine, 0 no file, -1 there but not right
PX_LATE2 static int hst_read(hst_t* h) {
    fat32_info_t in;
    if (fat32_lookup(PX_STRL2("/SYSTEM/HOMES.ST"), &in, 0) != FSE_OK || (in.attr & 0x10)) return 0;
    if (in.size < HST_HDR + 32 || in.size > HST_BYTES || (in.size - HST_HDR - 32) % sizeof(sent_t)) return -1;
    uint8_t* b = (uint8_t*)kmalloc(in.size);
    if (!b) return -1;
    int r = -1;
    uint8_t m[32];
    static const uint8_t mg[8] __attribute__((section(".pxl_rodata2"))) = { 'P', 'X', 'H', 'S', 1, 0, 0, 0 };
    if (fat32_read_file(in.cluster, in.size, b) == in.size && hst_mac(b, in.size - 32, m)
        && !(hdiff16(m, b + in.size - 32) | hdiff16(m + 16, b + in.size - 16)) && !bdiff8(b, mg)
        && le32(b + 8) == (in.size - HST_HDR - 32) / sizeof(sent_t)) {
        h->n = le32(b + 8);
        h->hflags = le32(b + 12);
        h->epoch = (uint64_t)le32(b + 16) | (uint64_t)le32(b + 20) << 32;
        memcpy(h->e, b + HST_HDR, h->n * sizeof(sent_t));
        r = 1;
    }
    kfree(b);
    return r;
}

// The file from h with this epoch (b: HST_BYTES of kmalloc, now the file system's)
PX_LATE2 static int hst_save(const hst_t* h, uint64_t epoch, uint8_t* b, int sync) {
    uint32_t len = HST_HDR + h->n * (uint32_t)sizeof(sent_t) + 32;
    memset(b, 0, HST_HDR);
    b[0] = 'P'; b[1] = 'X'; b[2] = 'H'; b[3] = 'S'; b[4] = 1;
    for (int i = 0; i < 4; i++) { b[8 + i] = (uint8_t)(h->n >> (8 * i)); b[12 + i] = (uint8_t)(h->hflags >> (8 * i)); }
    for (int i = 0; i < 8; i++) b[16 + i] = (uint8_t)(epoch >> (8 * i));
    memcpy(b + HST_HDR, h->e, h->n * sizeof(sent_t));
    if (!hst_mac(b, len - 32, b + len - 32)) { kfree(b); return 0; }
    uint32_t wf = FSW_ROOT | FSW_GIFT | FSW_ATTR_SET | ((uint32_t)(FAT_ATTR_RO | FAT_ATTR_SYS | FAT_ATTR_HIDDEN) << 24);
    int ok = fat32_save(PX_STRL2("/SYSTEM/HOMES.ST"), b, len, wf) == FSE_OK;
    if (ok && sync) ok = fat32_sync();
    return ok;
}

PX_LATE2 static sent_t* hst_find(hst_t* h, const uint8_t id[16], int add) {
    for (uint32_t i = 0; i < h->n; i++) if (!hdiff16(h->e[i].id, id)) return &h->e[i];
    if (!add || h->n == HST_MAX) return NULL;
    sent_t* e = &h->e[h->n++];
    memset(e, 0, sizeof *e);
    memcpy(e->id, id, 16);
    return e;
}

// The work asked for, by one caller at a time (a caller that finds another at
// it leaves it there: the one at work goes round again). Each save carries the
// counter's value, a bump the value one more, flushed, and then the counter.
PX_LATE2 static void hst_run(void) {
    for (;;) {
        uint8_t* b = (uint8_t*)kmalloc(HST_BYTES);
        uint64_t fl = spin_lock_irqsave(&hst_lock);
        hst_t* h = hst;
        if (!h || !b || !(hst_dirty || hst_bump_due)) {
            hst_t* gone = NULL;
            if (h && hst_close_due && !(hst_dirty || hst_bump_due)) { gone = h; hst = NULL; hst_close_due = 0; }
            if (!b) hst_dirty = hst_bump_due = 0;
            hst_busy = 0;
            spin_unlock_irqrestore(&hst_lock, fl);
            if (b) kfree(b);
            if (gone) { crypto_wipe(gone, sizeof *gone); kfree(gone); }
            return;
        }
        int bump = hst_bump_due, sync = bump || hst_dirty > 1;
        hst_bump_due = hst_dirty = 0;
        uint64_t ep = bump ? h->T + 1 : h->T;
        hst_t* c = (hst_t*)kmalloc(sizeof *c);
        if (c) memcpy(c, h, sizeof *c);
        spin_unlock_irqrestore(&hst_lock, fl);
        if (!c) { kfree(b); continue; }
        int ok = hst_save(c, ep, b, sync);
        uint64_t v = 0;
        int r = ok && bump ? tpm_counter(c->pw, TPMC_BUMP, &v) : TPMC_ERROR;
        crypto_wipe(c, sizeof *c);
        kfree(c);
        fl = spin_lock_irqsave(&hst_lock);
        if (bump && r == TPMC_OK && hst) {
            hst->T = v;
            if (v != ep) hst_dirty |= 2;              // not the value written: write the one it is
        }
        spin_unlock_irqrestore(&hst_lock, fl);
        if (!ok || (bump && r != TPMC_OK)) {
            write_serial(PX_STRL2("[VAULT] home counter: "));
            write_serial(!ok ? PX_STRL2("record not saved\n") : PX_STRL2("counter did not go up\n"));
        }
    }
}

// what: 1 save, 2 save and flush, 4 the counter up, 8 then close
PX_LATE2 static void hst_kick(int what) {
    uint64_t fl = spin_lock_irqsave(&hst_lock);
    if (!hst) { spin_unlock_irqrestore(&hst_lock, fl); return; }
    if ((what & 3) > hst_dirty) hst_dirty = what & 3;
    if (what & 4) hst_bump_due = 1;
    if (what & 8) hst_close_due = 1;
    if (hst_busy) { spin_unlock_irqrestore(&hst_lock, fl); return; }
    hst_busy = 1;
    spin_unlock_irqrestore(&hst_lock, fl);
    hst_run();
}

// map_write: tag is the new map's. before 1: the record says new and old map, flushed
// (then the map is written); before 0, after it: the old one goes
PX_LATE2 static void hst_map(const uint8_t tag[16], int before) {
    uint64_t fl = spin_lock_irqsave(&hst_lock);
    sent_t* e = hst ? hst_find(hst, hst->me, 1) : NULL;
    if (e && before) { memcpy(e->b, e->a, 16); memcpy(e->a, tag, 16); e->flags &= ~(uint32_t)SE_ROLLED; }
    else if (e && !hdiff16(e->a, tag)) memset(e->b, 0, 16);
    spin_unlock_irqrestore(&hst_lock, fl);
    if (e) hst_kick(before ? 2 : 1);
}

// The tag of the map file now on the disk (its Poly1305 tag: new with each write): 1, or 0 none
PX_LATE2 static int map_tag(uint8_t tag[16]) {
    fat32_info_t in;
    if (fat32_lookup(mpath, &in, 0) != FSE_OK || (in.attr & 0x10) || in.size < MAP_HDR) return 0;
    uint8_t* b = (uint8_t*)kmalloc(in.size);
    if (!b) return 0;
    int r = fat32_read_file(in.cluster, in.size, b) == in.size;
    if (r) memcpy(tag, b + 32, 16);
    kfree(b);
    return r;
}

// Login, before the home check: the counter, the record, and this user's map
PX_LATE2 static void hst_open(const char* user) {
    hst_roll = 0;
    hst_t* h = (hst_t*)kmalloc(sizeof *h);
    if (!h) return;
    memset(h, 0, sizeof *h);
    uint64_t T = 0;
    int r = TPMC_NONE;
    if (app_machine_kdf(PX_STRL2("proxima nv counter auth"), NULL, 0, h->pw)) r = tpm_counter(h->pw, TPMC_READ, &T);
    if (r == TPMC_NONE) { crypto_wipe(h, sizeof *h); kfree(h); return; }   // no TPM: as before
    if (r == TPMC_ERROR) {
        terminal_puts(PX_STRL2("Home check: the TPM's counter did not answer, so this start can't tell whether the whole disk was put back.\n"));
        write_serial(PX_STRL2("[VAULT] home counter: no answer\n"));
        crypto_wipe(h, sizeof *h); kfree(h); return;
    }
    hst_id(user, h->me);
    int st = hst_read(h);
    if (r == TPMC_MISSING) {
        // No counter: the first start with one. But a record that this machine's
        // key still opens means the counter was there and was taken out of the
        // TPM (clearing the TPM would have lost the machine key too)
        if (tpm_counter(h->pw, TPMC_MAKE, &T) != TPMC_OK) {
            terminal_puts(PX_STRL2("Home check: the TPM did not make the counter, so a whole-disk put-back can't be told this time.\n"));
            crypto_wipe(h, sizeof *h); kfree(h); return;
        }
        h->T = T;
        if (st != 0) {
            hst_roll = 5;
            if (st < 0) { h->n = 0; h->hflags = HS_ALL; }
            for (uint32_t i = 0; i < h->n; i++) h->e[i].flags |= SE_ROLLED;
        }
        write_serial(PX_STRL2("[VAULT] home counter made\n"));
    } else {
        h->T = T;
        if (st <= 0) hst_roll = st == 0 ? 3 : 4;
        else if (h->epoch == T + 1) {                // a power cut before the counter went up: up it now
            uint64_t v = 0;
            if (tpm_counter(h->pw, TPMC_BUMP, &v) == TPMC_OK) h->T = v;
            if (h->T != h->epoch) hst_roll = 1;
        } else if (h->epoch != T) hst_roll = 1;
        if (hst_roll) {                              // every home on this disk: held at its next login
            if (st <= 0) { h->n = 0; h->hflags = HS_ALL; }
            for (uint32_t i = 0; i < h->n; i++) h->e[i].flags |= SE_ROLLED;
        }
    }
    sent_t* e = hst_find(h, h->me, 0);
    uint8_t tag[16];
    int has = map_tag(tag);
    if (!hst_roll) {
        if (e && (e->flags & SE_ROLLED)) hst_roll = 1;
        else if (!e && (h->hflags & HS_ALL)) hst_roll = 3;
        else if (e && (!has || (hdiff16(tag, e->a) && hdiff16(tag, e->b)))) hst_roll = 2;
    }
    write_serial(PX_STRL2("[VAULT] home counter "));
    write_serial_hex(h->T);
    write_serial(PX_STRL2(" record "));
    write_serial_hex(h->epoch);
    write_serial(PX_STRL2(" found "));
    write_serial_hex((uint64_t)hst_roll);
    write_serial(PX_STRL2("\n"));
    uint64_t fl = spin_lock_irqsave(&hst_lock);
    if (hst) { spin_unlock_irqrestore(&hst_lock, fl); crypto_wipe(h, sizeof *h); kfree(h); return; }   // the last session still closing
    hst = h;
    spin_unlock_irqrestore(&hst_lock, fl);
    if (hst_roll) hst_kick(2);    // the marks on the other homes, now
}

// Write the map: the records as they are now, after a sync (so every
// version it names is on the disk). clean: the session ends here (logout).
PX_LATE2 static int map_write_late(int clean) {
    uint64_t fl = spin_lock_irqsave(&map_lock);
    if (!map_on || map_busy) { spin_unlock_irqrestore(&map_lock, fl); return 0; }
    map_busy = 1;
    uint32_t n = mcount, size = MAP_HDR + MAP_PLAIN_HDR + n * (uint32_t)sizeof(mrec_t);
    spin_unlock_irqrestore(&map_lock, fl);
    uint8_t* b = (uint8_t*)kmalloc(size + 64 * (uint32_t)sizeof(mrec_t));   // room for a few more meanwhile
    if (!b) { map_busy = 0; return 0; }
    uint8_t k[32], ad[8] = { 'P', 'X', 'H', 'M', 1, 0, 0, 0 };
    fl = spin_lock_irqsave(&map_lock);
    uint32_t got = 0, room = n + 64;
    uint64_t g = __atomic_load_n(&hgen, __ATOMIC_RELAXED);
    mrec_t* out = (mrec_t*)(b + MAP_HDR + MAP_PLAIN_HDR);
    for (uint32_t i = 0; i < mcap && got < room; i++) if (rec_used(&mtab[i])) out[got++] = mtab[i];
    __atomic_store_n(&fcrypt_map_due, 0, __ATOMIC_RELEASE);   // a change after this copy sets it again
    memcpy(k, hmap_key, 32);
    spin_unlock_irqrestore(&map_lock, fl);
    uint8_t* p = b + MAP_HDR;
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(g >> (8 * i));
    uint32_t flags = clean ? 1 : 0;
    for (int i = 0; i < 4; i++) { p[8 + i] = (uint8_t)(flags >> (8 * i)); p[12 + i] = (uint8_t)(got >> (8 * i)); }
    size = MAP_HDR + MAP_PLAIN_HDR + got * (uint32_t)sizeof(mrec_t);
    memset(b, 0, MAP_HDR);
    memcpy(b, ad, 8);
    random_bytes(b + 8, 24);
    crypto_aead_lock(p, b + 32, k, b + 8, ad, 8, p, size - MAP_HDR);
    crypto_wipe(k, sizeof k);
    fat32_sync();                         // every version the map names is on the disk first
    uint8_t tag[16];
    memcpy(tag, b + 32, 16);
    hst_map(tag, 1);                      // stage 62: the record names this map first
    uint32_t wf = FSW_ROOT | FSW_GIFT | FSW_ATTR_SET | ((uint32_t)(FAT_ATTR_RO | FAT_ATTR_SYS | FAT_ATTR_HIDDEN) << 24);
    int rc = fat32_save(mpath, b, size, wf);
    if (rc != FSE_OK) __atomic_store_n(&fcrypt_map_due, 1, __ATOMIC_RELEASE);   // try again later
    else if (__atomic_load_n(&hst, __ATOMIC_ACQUIRE) && fat32_sync()) hst_map(tag, 0);
    map_saved_ms = sched_now_ms();
    map_busy = 0;
    return rc == FSE_OK;
}
// stage 62: the body is map_write_late (.pxl_text); this stub keeps the old size here
PX_COLD static int map_write(int clean) {
    PX_FILL(746);
    return map_write_late(clean);
}

// Core 0's idle loop while the map has changes: written once changes have
// paused for 200 ms, and not more than once a second
PX_COLD void fcrypt_map_idle(void) {
    uint64_t now = sched_now_ms();
    if (now - map_changed_ms < 200 || now - map_saved_ms < 1000) return;
    if (!fat32_lock_free()) return;
    map_write(0);
}

// Read the map file into the table: 1 read, 0 none, -1 did not open (*clean, *mg from it)
PX_COLD static int map_read(int* clean, uint64_t* mg) {
    fat32_info_t in;
    if (fat32_lookup(mpath, &in, 0) != FSE_OK || (in.attr & 0x10)) return 0;
    if (in.size < MAP_HDR + MAP_PLAIN_HDR || (in.size - MAP_HDR - MAP_PLAIN_HDR) % sizeof(mrec_t)) return -1;
    uint8_t* b = (uint8_t*)kmalloc(in.size);
    if (!b) return -1;
    int r = -1;
    uint8_t ad[8] = { 'P', 'X', 'H', 'M', 1, 0, 0, 0 };
    if (fat32_read_file(in.cluster, in.size, b) == in.size && !bdiff8(b, ad)
        && !crypto_aead_unlock(b + MAP_HDR, b + 32, hmap_key, b + 8, ad, 8, b + MAP_HDR, in.size - MAP_HDR)) {
        uint8_t* p = b + MAP_HDR;
        uint64_t g = 0;
        for (int i = 7; i >= 0; i--) g = (g << 8) | p[i];
        uint32_t flags = (uint32_t)p[8] | (uint32_t)p[9] << 8 | (uint32_t)p[10] << 16 | (uint32_t)p[11] << 24;
        uint32_t cnt = (uint32_t)p[12] | (uint32_t)p[13] << 8 | (uint32_t)p[14] << 16 | (uint32_t)p[15] << 24;
        if ((uint64_t)cnt * sizeof(mrec_t) == in.size - MAP_HDR - MAP_PLAIN_HDR) {
            const mrec_t* rs = (const mrec_t*)(p + MAP_PLAIN_HDR);
            uint64_t fl = spin_lock_irqsave(&map_lock);
            for (uint32_t i = 0; i < cnt; i++) if ((rs[i].kind & 3) == MK_FILE || (rs[i].kind & 3) == MK_DIR) m_put(&rs[i]);
            spin_unlock_irqrestore(&map_lock, fl);
            *clean = flags & 1;
            *mg = g;
            r = 1;
        }
    }
    crypto_wipe(b, in.size);
    kfree(b);
    return r;
}

// What the login scan saw of one entry inside the home
typedef struct {
    uint8_t tag[16];
    uint32_t dir, cluster;
    uint64_t gen;
    uint8_t nonce[7], kind;       // MK_FILE / MK_DIR
    uint8_t sealed, flags;        // flags: 1 held, 2 copy (cluster seen twice)
    uint8_t nlen;
    char name[MNAME];             // its plain name (cut)
} mobs_t;

#define SCAN_DIRS 4096
struct scan {
    uint32_t dirs[SCAN_DIRS];
    int n, base;
    uint32_t files;
    uint32_t cur;                 // the folder being listed
    mobs_t* obs;
    uint32_t on, ocap, obase;
};

PX_COLD static void obs_add(struct scan* s, const mobs_t* o) {
    if (s->on == s->ocap) {
        uint32_t cap = s->ocap ? s->ocap * 2 : 256;
        mobs_t* t = (mobs_t*)kmalloc(cap * sizeof(mobs_t));
        if (!t) return;
        if (s->obs) { memcpy(t, s->obs, s->on * sizeof(mobs_t)); kfree(s->obs); }
        s->obs = t;
        s->ocap = cap;
    }
    s->obs[s->on++] = *o;
}

// Stage 59: the scan reads the stored names with the name keys made but
// not yet in use (fcrypt_names still 0, so the listing hands over names as
// stored): the map keeps each one's plain name for its report
PX_COLD static int scan_cb(const char* name, int len, const fat32_dirent_t* d, uint32_t slot, void* x) {
    (void)slot;
    struct scan* s = (struct scan*)x;
    if (!name) { s->n = s->base; s->on = s->obase; return 0; }   // the folder changed: start it over
    // A name kept from before stage 58 is found only by a second search as it is
    int stored = fcrypt_name_looks_stored(name, len);
    if (!stored) __atomic_store_n(&fcrypt_legacy, 1, __ATOMIC_RELAXED);
    else if (looks_v1(name, len)) __atomic_store_n(&fcrypt_v1names, 1, __ATOMIC_RELAXED);   // stage 58 names: a second search
    uint32_t c = ((uint32_t)d->fst_clus_hi << 16) | d->fst_clus_lo;
    mobs_t o;
    memset(&o, 0, sizeof o);
    int keep = stored && tag_of_str(name, len, o.tag);
    if (keep) {
        char p[FCRYPT_NAME_MAX + 1];
        int pl = name_dec_with(nmac, nenc, s->cur, name, len, p, sizeof p);
        if (pl > MNAME) pl = MNAME;
        if (pl > 0) { memcpy(o.name, p, (size_t)pl); o.nlen = (uint8_t)pl; }
        crypto_wipe(p, sizeof p);
    }
    o.dir = s->cur;
    o.cluster = c;
    if (d->attr & 0x10) {
        if (c >= 2 && s->n < SCAN_DIRS) s->dirs[s->n++] = c;
        else if (c >= 2) __atomic_store_n(&fcrypt_legacy, 1, __ATOMIC_RELAXED);   // not looked at: may have some
        o.kind = MK_DIR;
    } else {
        uint8_t nonce[7];
        o.kind = MK_FILE;
        if (c >= 2 && d->file_size && fcrypt_entry_nonce(d, nonce)) {
            int sealed = (d->attr & FCRYPT_SEALED) != 0;
            fent_t e;
            if (lookup(c, &e, NULL)) o.flags |= 2;          // another entry starts on this cluster: a copy
            add(c, d->file_size, sealed ? 0 : d->file_size, sealed, nonce, 0);   // sealed: size and number from its end block
            fcache_forget_cluster(c);     // a copy cached while locked holds the encrypted bytes
            s->files++;
            o.sealed = (uint8_t)sealed;
            memcpy(o.nonce, nonce, 7);
        }
    }
    if (keep) obs_add(s, &o);
    return 0;
}

// The path of a record (from the map's own folder records), for the report
PX_COLD static void rec_path(uint32_t root, const mrec_t* r, char* out, int cap) {
    const mrec_t* chain[12];
    int depth = 0;
    uint32_t d = r->dir;
    while (d != root && depth < 12) {
        const mrec_t* up = NULL;
        for (uint32_t i = 0; i < mcap && !up; i++)
            if ((mtab[i].kind & 3) == MK_DIR && mtab[i].cluster == d) up = &mtab[i];
        if (!up) break;
        chain[depth++] = up;
        d = up->dir;
    }
    int o = 0;
    for (int i = 0; fhome[i] && o < cap - 1; i++) out[o++] = fhome[i];
    if (d != root && o < cap - 4) { out[o++] = '/'; out[o++] = '.'; out[o++] = '.'; }
    for (int k = depth; k >= 0; k--) {
        const mrec_t* x = k ? chain[k - 1] : r;
        if (o < cap - 1) out[o++] = '/';
        for (int i = 0; i < x->nlen && o < cap - 1; i++) out[o++] = x->name[i];
    }
    out[o] = 0;
}

PX_COLD static void tputn(uint64_t v) {
    char b[24];
    int i = 23;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    terminal_puts(b + i);
}

PX_COLD static void say_rec(uint32_t root, const char* what, const mrec_t* r, uint32_t* shown) {
    if ((*shown)++ >= 8) return;
    char p[160];
    rec_path(root, r, p, sizeof p);
    terminal_puts(PX_STR("  ")); terminal_puts(what); terminal_puts(p); terminal_putc('\n');
    crypto_wipe(p, sizeof p);
}

// Hold the home's entries against its map; build the map anew from them
PX_COLD static void home_check(struct scan* s, uint32_t root) {
    int clean = 0;
    uint64_t mg = 0;
    int st = map_read(&clean, &mg);
    chk_missing = chk_older = chk_held = chk_dirs = chk_moved = chk_new = 0;
    chk_state = st > 0 ? 1 : st < 0 ? 2 : 0;
    uint64_t top = mg;
    uint32_t shown = 0;
    int full = s->n < SCAN_DIRS;
    // the version numbers from the end blocks
    for (uint32_t i = 0; i < s->on; i++) {
        mobs_t* o = &s->obs[i];
        fent_t e;
        if (o->kind == MK_FILE && o->sealed && lookup(o->cluster, &e, NULL)) o->gen = e.vgen;
        if (o->gen > top) top = o->gen;
        if (o->flags & 2)        // a copy: the first entry on that cluster is one too
            for (uint32_t j = 0; j < i; j++) if (s->obs[j].cluster == o->cluster) s->obs[j].flags |= 2;
    }
    __atomic_store_n(&hgen, top, __ATOMIC_RELAXED);
    if (st > 0) {
        int head = 0;
#define HEAD() do { if (!head) { head = 1; terminal_puts(PX_STR("Home check: your home folder changed since your last session.\n")); } } while (0)
        for (uint32_t i = 0; i < s->on; i++) {
            mobs_t* o = &s->obs[i];
            mrec_t* r = m_find(o->tag);
            if (o->flags & 2) {
                o->flags |= 1; chk_new++;
                if (r && rec_used(r)) r->kind |= MK_SEEN;
                HEAD(); mrec_t t; memset(&t, 0, sizeof t); t.dir = o->dir; memcpy(t.name, o->name, o->nlen); t.nlen = o->nlen;
                say_rec(root, PX_STR("Copied onto another file's contents, kept closed: "), &t, &shown);
                continue;
            }
            if (r && rec_used(r)) {
                r->kind |= MK_SEEN;
                if (o->kind == MK_DIR) {
                    if ((r->kind & 3) != MK_DIR) {
                        chk_dirs++; HEAD(); say_rec(root, PX_STR("A file's name now leads to a folder: "), r, &shown);
                    } else if (r->cluster != o->cluster) {
                        chk_dirs++; HEAD(); say_rec(root, PX_STR("Folder now leads to another folder: "), r, &shown);
                    }
                    continue;
                }
                if ((r->kind & 3) == MK_DIR) {
                    o->flags |= 1; chk_dirs++;
                    HEAD(); say_rec(root, PX_STR("A folder's name now leads to a file, kept closed: "), r, &shown);
                    continue;
                }
                int same = r->cluster == o->cluster && !bdiff7(r->nonce, o->nonce);
                if (same) {
                    if (r->kind & MK_HELD) { o->flags |= 1; chk_held++; }
                } else if (o->sealed && o->gen > mg) {
                    // saved after the map was written (a power cut): as it is
                } else if (o->sealed) {
                    o->flags |= 1; chk_older++;
                    HEAD(); say_rec(root, PX_STR("Older or other version put back, kept closed: "), r, &shown);
                } else if (clean) {
                    chk_moved++; HEAD(); say_rec(root, PX_STR("Changed while you were away: "), r, &shown);
                }
                continue;
            }
            if (o->kind == MK_DIR || !o->sealed || o->gen > mg) continue;   // new since the map was written
            // an old number under a name the map does not have: a rename the
            // map missed (the same version, its old name gone), or put back
            mrec_t* was = NULL;
            for (uint32_t k = 0; k < mcap && !was; k++)
                if ((mtab[k].kind & 3) == MK_FILE && !(mtab[k].kind & MK_SEEN) && mtab[k].cluster == o->cluster
                    && !bdiff7(mtab[k].nonce, o->nonce)) was = &mtab[k];
            if (was) {
                was->kind |= MK_SEEN;
                if (was->kind & MK_HELD) { o->flags |= 1; chk_held++; }
                if (clean) { chk_moved++; HEAD(); say_rec(root, PX_STR("Renamed or moved while you were away: "), was, &shown); }
                continue;
            }
            o->flags |= 1; chk_new++;
            HEAD(); mrec_t t; memset(&t, 0, sizeof t); t.dir = o->dir; memcpy(t.name, o->name, o->nlen); t.nlen = o->nlen;
            say_rec(root, PX_STR("Older file put back, kept closed: "), &t, &shown);
        }
        for (uint32_t k = 0; full && k < mcap; k++) {
            if (!rec_used(&mtab[k]) || (mtab[k].kind & MK_SEEN)) continue;
            chk_missing++; HEAD(); say_rec(root, PX_STR("Missing: "), &mtab[k], &shown);
        }
        if (head) {
            if (shown > 8) { terminal_puts(PX_STR("  and ")); tputn(shown - 8); terminal_puts(PX_STR(" more.\n")); }
            if (chk_older || chk_new || chk_held)
                terminal_puts(PX_STR("Files kept closed open again once you save over them, delete them, or type: vault accept\n"));
            if (!clean) terminal_puts(PX_STR("Your last session did not end with logout, so changes from its last moments may show here.\n"));
        }
#undef HEAD
    } else if (st < 0) {
        terminal_puts(PX_STR("Home check: the record of your home folder did not open (changed, or the key was reset). A new one starts now.\n"));
    }
    // The map anew: what is on the disk now, with the closed files marked
    uint64_t fl = spin_lock_irqsave(&map_lock);
    if (mtab) memset(mtab, 0, mcap * sizeof(mrec_t));
    mcount = 0;
    if (dtab) memset(dtab, 0, dcap * 4);
    dcount = 0;
    d_add(root);
    for (uint32_t i = 0; i < s->on; i++) {
        mobs_t* o = &s->obs[i];
        mrec_t r;
        memset(&r, 0, sizeof r);
        memcpy(r.tag, o->tag, 16);
        r.dir = o->dir; r.cluster = o->cluster; r.gen = o->gen;
        memcpy(r.nonce, o->nonce, 7);
        r.kind = (uint8_t)(o->kind | ((o->flags & 1) ? MK_HELD : 0));
        memcpy(r.name, o->name, o->nlen); r.nlen = o->nlen;
        m_put(&r);
        if (o->kind == MK_DIR) d_add(o->cluster);
    }
    __atomic_store_n(&map_on, 1, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&map_lock, fl);
    // the closed files read as refused from now on
    uint32_t held = 0;
    fl = spin_lock_irqsave(&fr_lock);
    for (uint32_t i = 0; i < s->on; i++) {
        if (!(s->obs[i].flags & 1) || s->obs[i].cluster < 2) continue;
        fent_t* f = find_locked(s->obs[i].cluster, 0);
        if (f) { f->held = 1; held++; }
    }
    spin_unlock_irqrestore(&fr_lock, fl);
    write_serial(PX_STR("[VAULT] home check: map "));
    write_serial_hex((uint64_t)chk_state);
    write_serial(PX_STR(" missing ")); write_serial_hex(chk_missing);
    write_serial(PX_STR(" older ")); write_serial_hex(chk_older);
    write_serial(PX_STR(" put back ")); write_serial_hex(chk_new);
    write_serial(PX_STR(" held ")); write_serial_hex(held);
    write_serial(PX_STR(" folders ")); write_serial_hex(chk_dirs);
    write_serial(PX_STR(" moved ")); write_serial_hex(chk_moved);
    write_serial(PX_STR(" clean ")); write_serial_hex((uint64_t)clean);
    write_serial(PX_STR("\n"));
}

// Stage 62: after the home check, when hst_open found a put-back copy: every
// file in the home kept closed (vault accept opens them)
PX_LATE2 static void hst_hold(struct scan* s) {
    int why = hst_roll;
    hst_seen = why;
    if (!why) return;
    uint32_t n = 0;
    uint64_t fl = spin_lock_irqsave(&map_lock);
    for (uint32_t i = 0; i < mcap; i++) {
        if (!rec_used(&mtab[i]) || (mtab[i].kind & 3) != MK_FILE) continue;
        if (!(mtab[i].kind & MK_HELD)) { mtab[i].kind |= MK_HELD; n++; }
    }
    if (n) map_touch();
    spin_unlock_irqrestore(&map_lock, fl);
    fl = spin_lock_irqsave(&fr_lock);
    for (uint32_t i = 0; i < s->on; i++) {
        if (s->obs[i].kind != MK_FILE || s->obs[i].cluster < 2) continue;
        fent_t* f = find_locked(s->obs[i].cluster, 0);
        if (f) f->held = 1;
    }
    spin_unlock_irqrestore(&fr_lock, fl);
    chk_held += n;
    terminal_puts(PX_STRL2("Home check: "));
    volatile int vw = why;            // compared one by one: no table in .rodata for these
    if (vw == 1) terminal_puts(PX_STRL2("this disk is an older copy than the one this machine last used (its TPM counter is ahead of the disk)"));
    else if (vw == 2) terminal_puts(PX_STRL2("your home's record was swapped for an older one or removed"));
    else if (vw == 5) terminal_puts(PX_STRL2("the TPM's counter for this disk was removed from the chip"));
    else terminal_puts(PX_STRL2("the record that ties this disk to the TPM's counter is gone or was changed"));
    terminal_puts(PX_STRL2(", so every file in your home is kept closed. Check them, then type: vault accept\n"));
    write_serial(PX_STRL2("[VAULT] whole home held: "));
    write_serial_hex((uint64_t)why);
    write_serial(PX_STRL2(" files "));
    write_serial_hex(n);
    write_serial(PX_STRL2("\n"));
}

PX_LATE2 static int unlock_late(const char* home, const uint8_t key[32]) {
    fcrypt_lock();
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    memcpy(fkey, key, 32);
    int n = 0;
    while (home[n] && n < FS_PATH_MAX - 1) { fhome[n] = home[n]; n++; }
    fhome[n] = 0;
    fhome_len = n;
    fkey_ok = 1;
    name_keys_make();
    spin_unlock_irqrestore(&fr_lock, fl);
    fat32_info_t in;
    if (fat32_lookup(home, &in, 0) != FSE_OK || !(in.attr & 0x10)) return 0;
    struct scan* s = (struct scan*)kmalloc(sizeof *s);
    if (!s) return 0;
    memset(s, 0, sizeof *s);
    s->dirs[s->n++] = in.cluster;
    // Each folder in turn: its files go in the table, its folders on the list
    for (int i = 0; i < s->n; i++) {
        s->base = s->n;
        s->cur = s->dirs[i];
        s->obase = s->on;
        fat32_list_dir(s->dirs[i], 0, scan_cb, s, NULL);
    }
    uint32_t files = s->files;
    uint32_t bad = sizes_from_tails();
    names_on();
    // Stage 59: the map's key and file, then the check
    static const char mk[] __attribute__((section(".rodata.px"))) = "proxima home map v1";
    crypto_blake2b_keyed(hmap_key, 32, key, 32, (const uint8_t*)mk, sizeof mk - 1);
    {
        static const char pre[] __attribute__((section(".rodata.px"))) = "/SYSTEM/";
        static const char ext[] __attribute__((section(".rodata.px"))) = ".VLT";
        int o = 0;
        for (int i = 0; pre[i]; i++) mpath[o++] = pre[i];
        for (int i = 6; i < n && o < (int)sizeof mpath - 5; i++) mpath[o++] = home[i];
        for (int i = 0; ext[i]; i++) mpath[o++] = ext[i];
        mpath[o] = 0;
    }
    hst_open(home + 6);               // stage 62: the TPM's counter and the record, first
    home_check(s, in.cluster);
    hst_hold(s);
    if (s->obs) { crypto_wipe(s->obs, s->ocap * sizeof(mobs_t)); kfree(s->obs); }
    crypto_wipe(s, sizeof *s);
    kfree(s);
    map_write(0);                     // the map as it is now (and "not ended with logout")
    hst_kick(4);                      // stage 62: the counter up (a copy from before now shows)
    write_serial(PX_STR("[VAULT] home open, encrypted files "));
    write_serial_hex(files);
    if (bad) { write_serial(PX_STR(" not opening ")); write_serial_hex(bad); }
    write_serial(PX_STR("\n"));
    return 1;
}
// stage 62: the body is unlock_late (.pxl_text); this stub keeps the old size here
PX_COLD int fcrypt_unlock(const char* home, const uint8_t key[32]) {
    PX_FILL(745);
    return unlock_late(home, key);
}

PX_LATE3 static void lock_late3(void);
// stage 65: the body is lock_late3 (.pxl_text3); this stub keeps the old size here
PX_LATE static void lock_late(void) {
    PX_FILL(640);
    lock_late3();
}
// stage 61: the body is lock_late (.pxl_text); this stub keeps the old size here
PX_COLD void fcrypt_lock(void) {
    PX_FILL(572);
    lock_late();
}

// `vault bench` (stage 61): save a 4 MB file in the open home, read it back
// from the disk both ways the kernel does (into one buffer, into pages),
// check every byte, and say how fast; then it goes
PX_LATE static uint64_t vb_tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
PX_LATE static void vb_rate(const char* what, uint32_t bytes, uint64_t cycles) {
    terminal_puts(what);
    uint64_t us = tsc_per_ms ? cycles * 1000 / tsc_per_ms : 0;
    tputn(us ? (uint64_t)bytes / us : 0);         // bytes per us = MB/s
    terminal_puts(PX_STRL(" MB/s "));
    write_serial(PX_STRL("[VAULT] bench ")); write_serial(what);
    write_serial_hex(us ? (uint64_t)bytes / us : 0); write_serial(PX_STRL("\n"));
}
PX_LATE static void vault_bench(void) {
    const uint32_t len = 4u << 20;
    char path[FS_PATH_MAX];
    int o = 0;
    for (int i = 0; fhome[i] && o < FS_PATH_MAX - 20; i++) path[o++] = fhome[i];
    static const char nm[] __attribute__((section(".pxl_rodata"))) = "/vault-bench.bin";
    for (int i = 0; nm[i]; i++) path[o++] = nm[i];
    path[o] = 0;
    uint8_t* want = (uint8_t*)kmalloc(len);
    uint8_t* b = (uint8_t*)kmalloc(len);
    uint64_t* ph = (uint64_t*)kmalloc((len / 4096) * 8);
    uint32_t np = 0, bad = 0;
    int ok = want && b && ph;
    if (ok) {
        uint64_t x = 0x9E3779B97F4A7C15ull ^ vb_tsc();
        for (uint32_t i = 0; i < len; i += 8) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; memcpy(want + i, &x, 8); }
        memcpy(b, want, len);
        uint64_t j0 = fcrypt_crew_jobs, c0 = fcrypt_crew_chunks;
        uint64_t t0 = vb_tsc();
        ok = fat32_save(path, b, len, FSW_GIFT) == FSE_OK && fat32_sync();
        uint64_t t1 = vb_tsc();
        b = (uint8_t*)kmalloc(len);
        fat32_info_t in;
        ok = ok && b && fat32_lookup(path, &in, 0) == FSE_OK && in.size == len;
        if (ok) {
            vb_rate(PX_STRL("save+sync "), len, t1 - t0);
            fcache_forget_cluster(in.cluster);
            uint64_t t2 = vb_tsc();
            uint32_t got = fcrypt_read_file(in.cluster, in.size, b);
            uint64_t t3 = vb_tsc();
            for (uint32_t i = 0; i < len; i++) bad += b[i] != want[i];
            if (got != len) bad = len;
            vb_rate(PX_STRL("read "), len, t3 - t2);
            for (np = 0; np < len / 4096; np++) {
                void* pg = pmm_alloc_page();
                if (!pg) break;
                ph[np] = (uint64_t)pg;
            }
            if (np == len / 4096) {
                uint64_t t4 = vb_tsc();
                int pok = fcrypt_read_pages(in.cluster, in.size, ph);
                uint64_t t5 = vb_tsc();
                for (uint32_t i = 0; pok && i < np; i++) {
                    const uint8_t* pg = (const uint8_t*)(ph[i] + HHDM_OFFSET);
                    for (uint32_t k = 0; k < 4096; k++) bad += pg[k] != want[i * 4096 + k];
                }
                if (!pok) bad = len;
                vb_rate(PX_STRL("read into pages "), len, t5 - t4);
            }
            for (uint32_t i = 0; i < np; i++) { crypto_wipe((void*)(ph[i] + HHDM_OFFSET), 4096); pmm_free_page((void*)ph[i]); }
            terminal_putc('\n');
            terminal_puts(bad ? PX_STRL("Bench: the file read back differs.\n") : PX_STRL("Bench: every byte read back as saved. Other cores did "));
            if (!bad) { tputn(fcrypt_crew_chunks - c0); terminal_puts(PX_STRL(" chunks of 64 KB in ")); tputn(fcrypt_crew_jobs - j0); terminal_puts(PX_STRL(" shared jobs.\n")); }
            write_serial(PX_STRL("[VAULT] bench bad ")); write_serial_hex(bad);
            write_serial(PX_STRL(" jobs ")); write_serial_hex(fcrypt_crew_jobs - j0);
            write_serial(PX_STRL(" chunks ")); write_serial_hex(fcrypt_crew_chunks - c0); write_serial(PX_STRL("\n"));
        }
        fat32_delete(path, 0);
    }
    if (!ok) terminal_puts(PX_STRL("Bench: could not save or find the test file.\n"));
    if (want) { crypto_wipe(want, len); kfree(want); }
    if (b) { crypto_wipe(b, len); kfree(b); }
    if (ph) kfree(ph);
}

// `vault`: the login check's result and the files kept closed; `vault
// accept` opens them (the user knows why they changed: a backup put back)
PX_LATE static int vault_cmd_late(const char* arg) {
    while (*arg == ' ') arg++;
    if (!__atomic_load_n(&map_on, __ATOMIC_ACQUIRE)) {
        terminal_puts(PX_STR("No encrypted home folder is open: log in first.\n"));
        return 0;
    }
    if (arg[0] == 'b' && arg[1] == 'e' && arg[2] == 'n') { vault_bench(); return 1; }
    int accept = arg[0] == 'a' && arg[1] == 'c' && arg[2] == 'c';
    uint32_t root = 0, held = 0, shown = 0;
    {
        fat32_info_t in;
        if (fat32_lookup(fhome, &in, 0) == FSE_OK) root = in.cluster;
    }
    if (!accept) {
        terminal_puts(PX_STR("Home check at login: "));
        volatile int vs = hst_seen;   // compared one by one: no table in .rodata for these
        if (vs == 1) terminal_puts(PX_STRL2("the disk was an older copy than the TPM's counter, so every file was kept closed.\n"));
        else if (vs == 2) terminal_puts(PX_STRL2("your home's record was swapped for an older one or removed, so every file was kept closed.\n"));
        else if (vs == 5) terminal_puts(PX_STRL2("the TPM's counter for this disk had been removed, so every file was kept closed.\n"));
        else if (vs) terminal_puts(PX_STRL2("the record tying the disk to the TPM's counter was gone or changed, so every file was kept closed.\n"));
        else if (chk_state == 0) terminal_puts(PX_STR("first map of this home made.\n"));
        else if (chk_state == 2) terminal_puts(PX_STR("the old map did not open, a new one was made.\n"));
        else if (!(chk_missing | chk_older | chk_new | chk_dirs | chk_moved)) terminal_puts(PX_STR("everything as you left it.\n"));
        else {
            tputn(chk_missing); terminal_puts(PX_STR(" missing, "));
            tputn(chk_older + chk_new); terminal_puts(PX_STR(" put back, "));
            tputn(chk_dirs); terminal_puts(PX_STR(" folders changed, "));
            tputn(chk_moved); terminal_puts(PX_STR(" renamed or changed.\n"));
        }
    }
    uint64_t fl = spin_lock_irqsave(&map_lock);
    for (uint32_t i = 0; i < mcap; i++) {
        if (!rec_used(&mtab[i]) || !(mtab[i].kind & MK_HELD)) continue;
        held++;
        if (accept) { mtab[i].kind &= (uint8_t)~MK_HELD; continue; }
        if (!shown) terminal_puts(PX_STR("Kept closed:\n"));
        say_rec(root, PX_STR(""), &mtab[i], &shown);
    }
    if (accept && held) map_touch();
    spin_unlock_irqrestore(&map_lock, fl);
    if (accept) {
        fl = spin_lock_irqsave(&fr_lock);
        for (uint32_t i = 0; i < fcap; i++) ftab[i].held = 0;
        spin_unlock_irqrestore(&fr_lock, fl);
        hst_seen = 0;
        tputn(held); terminal_puts(PX_STR(" files open again.\n"));
        write_serial(PX_STR("[VAULT] accept ")); write_serial_hex(held); write_serial(PX_STR("\n"));
    } else if (!held) {
        terminal_puts(PX_STR("No files are kept closed.\n"));
    } else if (shown > 8) {
        terminal_puts(PX_STR("  and ")); tputn(shown - 8); terminal_puts(PX_STR(" more.\n"));
    }
    if (!accept && held) terminal_puts(PX_STR("To open them: vault accept\n"));
    return 1;
}
// stage 61: the body is vault_cmd_late (.pxl_text); this stub keeps the old size here
PX_COLD int fcrypt_vault_cmd(const char* arg) {
    PX_FILL(1063);
    return vault_cmd_late(arg);
}

// userdel, and passwd NAME forget (a new key: the old map can't open): the map file goes
// Stage 62: the user's entry out of the record (the open session's, or the file's)
PX_LATE2 static void hst_forget(const char* user) {
    hst_t* h = (hst_t*)kmalloc(sizeof *h);
    uint8_t* b = (uint8_t*)kmalloc(HST_BYTES);
    if (!h || !b || !app_machine_kdf(PX_STRL2("proxima nv counter auth"), NULL, 0, h->pw)) {
        if (h) kfree(h);
        if (b) kfree(b);
        return;
    }
    uint8_t id[16];
    hst_id(user, id);
    int done = 0;
    uint64_t fl = spin_lock_irqsave(&hst_lock);
    if (hst) {
        sent_t* e = hst_find(hst, id, 0);
        if (e) { *e = hst->e[--hst->n]; }
        done = 1;
    }
    spin_unlock_irqrestore(&hst_lock, fl);
    if (done) {
        hst_kick(2);
        kfree(b);
    } else {
        memset(h, 0, sizeof *h);
        sent_t* e;
        if (hst_read(h) > 0 && (e = hst_find(h, id, 0)) != NULL) {
            *e = h->e[--h->n];
            if (!hst_save(h, h->epoch, b, 1)) write_serial(PX_STRL2("[VAULT] home counter: record not saved\n"));
        } else {
            kfree(b);
        }
    }
    crypto_wipe(h, sizeof *h);
    kfree(h);
}

PX_LATE2 static void map_forget_late(const char* user) {
    char p[48];
    static const char pre[] __attribute__((section(".rodata.px"))) = "/SYSTEM/";
    int o = 0;
    for (int i = 0; pre[i]; i++) p[o++] = pre[i];
    for (int i = 0; user[i] && o < (int)sizeof p - 5; i++) p[o++] = user[i];
    p[o++] = '.'; p[o++] = 'V'; p[o++] = 'L'; p[o++] = 'T'; p[o] = 0;
    fat32_delete(p, FSW_ROOT);
    hst_forget(user);
}
// stage 62: the body is map_forget_late (.pxl_text); this stub keeps the old size here
PX_COLD void fcrypt_map_forget(const char* user) {
    PX_FILL(95);
    map_forget_late(user);
}

// --- Login and logout ---------------------------------------------------------------

PX_COLD int fcrypt_key(uint8_t out[32]) {
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    int ok = fkey_ok;
    if (ok) memcpy(out, fkey, 32);
    spin_unlock_irqrestore(&fr_lock, fl);
    return ok;
}

// --- Reading --------------------------------------------------------------------------

PX_LATE3 static uint32_t read_file_late65(uint32_t start_cluster, uint32_t file_size, uint8_t* out);
// stage 65: the body is read_file_late65 (.pxl_text3); this stub keeps the old size here
PX_SIDE uint32_t fcrypt_read_file(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    PX_FILL(75);
    return read_file_late65(start_cluster, file_size, out);
}

PX_LATE3 static int read_pages_late(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys) {
    fat32_behind_wait(start_cluster);    // stage 64: a save of this file still behind goes out first
    int ok = fat32_read_pages(start_cluster, file_size, phys);
    if (__builtin_expect(fcrypt_n, 0) && ok && fcrypt_open_pages(start_cluster, file_size, phys) < 0) ok = 0;
    return ok;
}
// stage 64: the body is read_pages_late (.pxl_text3); this stub keeps the old size here
PX_SIDE int fcrypt_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys) {
    PX_FILL(61);
    return read_pages_late(start_cluster, file_size, phys);
}
// Stage 58: the lock helper the open-home code shares (spin_lock_slow.224,
// near the end of the kernel's hot code with terminal_post after it) came
// out 11 bytes shorter once the name cache took a lock too. This filler,
// listed after it in kernel/layout.order, keeps terminal_post where it was.
PX_PAD(veil_pad, 11)


// --- Stage 65 (Disk Hop): the system files ------------------------------------------
//
// With the machine key sealed in a TPM, everything written outside the homes
// and outside /EFI (the boot files, which the firmware reads) is stored the
// way the open home's files are: contents sealed (XChaCha20, padded, the end
// block, Poly1305 checked on every read) and names hidden, under a system
// key made from the machine key. So the accounts, the consent and home
// records, the maps and root's own files read as noise from a disk taken
// away, or from a start that the TPM does not trust. The folders HOME,
// SYSTEM, APPS and EFI at the top, and each home's own folder, keep their
// names (the paths that the kernel builds name them); names written before
// stage 65 stay as they are and are found by a second search, and the signed
// programs put on the disk when it was made stay plain (public, and checked
// by their signatures). Without a TPM the machine key sits on the disk next
// to what it would lock, so nothing changes.
PX_BSS_LATE11 static uint8_t skey[32], snmac[32], snenc[32];
PX_BSS_LATE11 static int skey_ok;
PX_BSS_LATE11 int fcrypt_sys;              // the system key is here: system files sealed, names hidden
PX_BSS_LATE11 static int sys_locked;       // sealed system files, but no system key this start
PX_BSS_LATE11 uint32_t fcrypt_sys_files, fcrypt_sys_bad, fcrypt_sys_moved;

// /EFI or below (case as FAT compares)
PX_LATE3 static int sys_efi(const char* p) {
    return p[0] == '/' && up(p[1]) == 'E' && up(p[2]) == 'F' && up(p[3]) == 'I' && (!p[4] || p[4] == '/');
}


PX_LATE3 static int lookup_late(uint32_t cluster, fent_t* out, uint8_t key[32]) {
    if (!__atomic_load_n(&fcrypt_n, __ATOMIC_ACQUIRE)) return 0;
    uint8_t gen = fat32_cluster_gen(cluster);
    int ok = 0;
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    fent_t* e = find_locked(cluster, 0);
    if (e && e->gen == gen) {
        int sys = (e->sealed & 2) != 0;    // stage 65: a system file's version, under the system key
        if (sys ? skey_ok : fkey_ok) {
            *out = *e;
            if (key) memcpy(key, sys ? skey : fkey, 32);
            ok = 1;
        }
    }
    spin_unlock_irqrestore(&fr_lock, fl);
    return ok;
}

// fcrypt_begin for what fcrypt_path said (2: a system file)
PX_LATE3 int fcrypt_begin2(int st, uint32_t first, uint32_t disk, uint32_t len, uint8_t nonce[7],
                           uint8_t key[32], uint64_t* gen) {
    if (st != 2) return fcrypt_begin(first, disk, len, nonce, key, gen);
    random_bytes(nonce, 7);
    *gen = 0;                            // (no map: the end block says 0)
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    int ok = skey_ok;
    memcpy(key, skey, 32);
    spin_unlock_irqrestore(&fr_lock, fl);
    if (ok) add(first, disk, len, 3, nonce, 0);
    else crypto_wipe(key, 32);
    return ok;
}

// Which part of a path a top-level name stands for: 1 /EFI, 2 /HOME, 3 /SYSTEM
// or /APPS (kept as they are), 4 a boot file the loader or the firmware reads
// (KERNEL.ELF, limine.conf, NvVars: plain), 0 any other (hidden)
PX_LATE3 int fcrypt_sys_top(const char* s, int n) {
    static const struct { char c[48]; } tops __attribute__((section(".pxl_rodata3"))) =
        { "EFI\0HOME\0SYSTEM\0APPS\0KERNEL.ELF\0LIMINE.CONF\0NVVARS" };
    const char* t = tops.c;
    for (int k = 0; k < 7; k++) {
        int m = 0;
        while (t[m]) m++;
        if (m == n) {
            int same = 1;
            for (int i = 0; i < n; i++) if (up(s[i]) != t[i]) { same = 0; break; }
            if (same) return k < 2 ? k + 1 : k < 4 ? 3 : 4;
        }
        t += m + 1;
    }
    return 0;
}

// The stored form of a system name: stage 60's, under the system name keys
PX_LATE3 static int sys_name_enc(uint32_t dir, const char* s, int len, char* out) {
    int k = n2_parts(len);
    if (len < 1 || !k || !__atomic_load_n(&skey_ok, __ATOMIC_ACQUIRE)) return -1;
    uint8_t b[136], nn[24];
    uint32_t cap = n2_cap(k), pl = cap - 8;
    memset(b, 0, sizeof b);
    memcpy(b + 8, s, (uint32_t)len);
    name_tag2(snmac, dir, b + 8, pl, b);
    name_nonce2(b, nn);
    crypto_chacha20_x(b + 8, b + 8, pl, snenc, nn, 0);
    uint64_t acc = 0;
    uint32_t bits = 0, o = 0, i = 0;
    for (int unit = 0; unit < 13 * k; unit++) {
        while (bits < 14) { acc = (acc << 8) | (i < cap ? b[i] : 0); i++; bits += 8; }
        uint32_t v = N2_BASE + (uint32_t)((acc >> (bits - 14)) & 0x3FFF);
        bits -= 14;
        acc &= (1ull << bits) - 1;
        out[o++] = (char)(0xE0 | (v >> 12));
        out[o++] = (char)(0x80 | ((v >> 6) & 63));
        out[o++] = (char)(0x80 | (v & 63));
    }
    out[o] = 0;
    crypto_wipe(b, sizeof b);
    return (int)o;
}

PX_LATE3 int fcrypt_sys_name_stored(uint32_t dir, const char* s, int len, fat_name_t* out) {
    if (len < 1 || len > FCRYPT_NAME_MAX) return 0;
    if (ec_get(dir, s, len, out)) return 1;
    if (!fat_name_parse(s, len, out)) return 0;
    char enc[240];
    int el = sys_name_enc(dir, s, len, enc);
    if (el < 0 || !fat_name_parse(enc, el, out)) return 0;
    v2_basis(out);
    ec_put(dir, s, len, out);
    return 1;
}

PX_LATE3 int fcrypt_sys_name_dec(uint32_t dir, const char* s, int n, char* out, int cap) {
    uint16_t u[78];
    if (!__atomic_load_n(&skey_ok, __ATOMIC_ACQUIRE)) return 0;
    int m = v2_units(s, n, u);
    return m ? name_dec_v2(snmac, snenc, dir, u, m, out, cap) : 0;
}

// The boot scan: each sealed file outside /HOME and /EFI goes in the table,
// its real size from its end block (one that does not open with the system
// key is refused when read)
struct sscan {
    uint32_t* dirs;
    int n, cap, base;
    uint32_t cur, root;
};

PX_LATE3 static int sscan_cb(const char* name, int len, const fat32_dirent_t* d, uint32_t slot, void* x) {
    (void)slot;
    struct sscan* s = (struct sscan*)x;
    if (!name) { s->n = s->base; return 0; }   // the folder changed: start it over
    uint32_t c = ((uint32_t)d->fst_clus_hi << 16) | d->fst_clus_lo;
    if (d->attr & 0x10) {
        if (c < 2 || c == s->root) return 0;
        if (s->cur == s->root) { int k = fcrypt_sys_top(name, len); if (k == 1 || k == 2) return 0; }
        if (s->n == s->cap) {
            int cap = s->cap ? s->cap * 2 : 64;
            if (cap > 65536) return 0;
            uint32_t* t = (uint32_t*)kmalloc((uint32_t)cap * 4);
            if (!t) return 0;
            if (s->dirs) { memcpy(t, s->dirs, (uint32_t)s->n * 4); kfree(s->dirs); }
            s->dirs = t;
            s->cap = cap;
        }
        s->dirs[s->n++] = c;
        return 0;
    }
    uint8_t nonce[7];
    if (c < 2 || !d->file_size || !(d->attr & FCRYPT_SEALED) || !fcrypt_entry_nonce(d, nonce)) return 0;
    fent_t e;
    memset(&e, 0, sizeof e);
    e.cluster = c;
    e.disk = d->file_size;
    memcpy(e.nonce, nonce, 7);
    uint8_t tail[FCRYPT_TAIL];
    uint64_t g = 0;
    int64_t L = e.disk >= 4096 && fat32_read_tail(c, e.disk, tail) ? tail_len(skey, &e, tail, &g) : -1;
    add(c, e.disk, L < 0 ? 0 : (uint32_t)L, 3, nonce, g);
    if (L < 0) {
        uint64_t fl = spin_lock_irqsave(&fr_lock);
        fent_t* f = find_locked(c, 0);
        if (f) f->bad = 1;
        spin_unlock_irqrestore(&fr_lock, fl);
        fcrypt_sys_bad++;
    }
    fcrypt_sys_files++;
    return 0;
}

PX_LATE3 static void sys_scan(void) {
    struct sscan s;
    memset(&s, 0, sizeof s);
    s.root = fat32_root_dir();
    s.dirs = (uint32_t*)kmalloc(64 * 4);
    if (!s.dirs) return;
    s.cap = 64;
    s.dirs[s.n++] = s.root;
    for (int i = 0; i < s.n; i++) {
        s.base = s.n;
        s.cur = s.dirs[i];
        fat32_list_dir(s.dirs[i], 0, sscan_cb, &s, NULL);
    }
    kfree(s.dirs);
}

// Any sealed file in the folder (its names are hidden: they are not looked up)
PX_LATE3 static int sealed_cb(const char* name, int len, const fat32_dirent_t* d, uint32_t slot, void* x) {
    (void)name; (void)len; (void)slot;
    if (d && !(d->attr & 0x10) && (d->attr & FCRYPT_SEALED)) *(int*)x = 1;
    return 0;
}

// users.c, once the file system is up and before the accounts load: the
// system key, if the machine key came from the TPM
PX_LATE3 void fcrypt_sys_start(void) {
    static const struct { char c[28]; } lbl __attribute__((section(".pxl_rodata3"))) = { "proxima system files v1" };
    static const struct { char c[28]; } nt __attribute__((section(".pxl_rodata3"))) = { "proxima system name tag v1" };
    static const struct { char c[28]; } nk __attribute__((section(".pxl_rodata3"))) = { "proxima system name key v1" };
    uint8_t k[32];
    if (!tpm_ready() || !app_machine_kdf(lbl.c, NULL, 0, k)) {
        // no key: a disk whose accounts are sealed stays shut (users.c)
        fat32_info_t in;
        int sealed = 0;
        if (fat32_lookup(PX_STRL3("/SYSTEM"), &in, 0) == FSE_OK && (in.attr & 0x10))
            fat32_list_dir(in.cluster, 0, sealed_cb, &sealed, NULL);
        if (sealed) {
            sys_locked = 1;
            write_serial(PX_STRL3("[VAULT] system files are sealed and this start has no machine key: locked\n"));
        }
        crypto_wipe(k, sizeof k);
        return;
    }
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    memcpy(skey, k, 32);
    crypto_blake2b_keyed(snmac, 32, skey, 32, (const uint8_t*)nt.c, 26);
    crypto_blake2b_keyed(snenc, 32, skey, 32, (const uint8_t*)nk.c, 26);
    __atomic_store_n(&skey_ok, 1, __ATOMIC_RELEASE);
    __atomic_fetch_add(&fhome_gen, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&fcrypt_sys, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&fcrypt_names, 1, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&fr_lock, fl);
    crypto_wipe(k, sizeof k);
    fcrypt_set_on(1);
    sys_scan();
    write_serial(PX_STRL3("[VAULT] system files sealed, known "));
    write_serial_hex(fcrypt_sys_files);
    if (fcrypt_sys_bad) { write_serial(PX_STRL3(" not opening ")); write_serial_hex(fcrypt_sys_bad); }
    write_serial(PX_STRL3("\n"));
}

PX_LATE3 int fcrypt_sys_locked(void) { return sys_locked; }

// After the accounts loaded: /SYSTEM's files from before stage 65 are sealed
// where they are (each saved again; their names stay as they are)
struct smig { int n; char name[16][FCRYPT_NAME_MAX + 1]; uint8_t attr[16]; };
PX_LATE3 static int smig_cb(const char* name, int len, const fat32_dirent_t* d, uint32_t slot, void* x) {
    (void)slot;
    struct smig* m = (struct smig*)x;
    if (!name) { m->n = 0; return 0; }
    if ((d->attr & (0x10 | FCRYPT_MARK)) || !d->file_size || len > FCRYPT_NAME_MAX || m->n == 16) return 0;
    memcpy(m->name[m->n], name, (uint32_t)len);
    m->name[m->n][len] = 0;
    m->attr[m->n] = d->attr;
    m->n++;
    return 0;
}

PX_LATE3 void fcrypt_sys_migrate(void) {
    if (!__atomic_load_n(&skey_ok, __ATOMIC_ACQUIRE)) return;
    static const struct { char c[9]; } sd __attribute__((section(".pxl_rodata3"))) = { "/SYSTEM/" };
    fat32_info_t in;
    if (fat32_lookup(PX_STRL3("/SYSTEM"), &in, 0) != FSE_OK || !(in.attr & 0x10)) return;
    struct smig* m = (struct smig*)kmalloc(sizeof *m);
    if (!m) return;
    memset(m, 0, sizeof *m);
    fat32_list_dir(in.cluster, 0, smig_cb, m, NULL);
    for (int i = 0; i < m->n; i++) {
        char path[FS_PATH_MAX];
        int o = 0;
        for (; sd.c[o]; o++) path[o] = sd.c[o];
        for (int k = 0; m->name[i][k] && o < FS_PATH_MAX - 1; k++) path[o++] = m->name[i][k];
        path[o] = 0;
        fat32_info_t f;
        if (fat32_lookup(path, &f, 0) != FSE_OK || (f.attr & (0x10 | FCRYPT_MARK)) || !f.size) continue;
        uint8_t* b = (uint8_t*)kmalloc(f.size);
        if (!b) continue;
        if (fat32_read_file(f.cluster, f.size, b) != f.size) { kfree(b); continue; }
        uint32_t fl = FSW_GIFT | FSW_ROOT | FSW_ATTR_SET | ((uint32_t)f.attr << 24);
        if (fat32_save(path, b, f.size, fl) == FSE_OK) fcrypt_sys_moved++;
    }
    crypto_wipe(m, sizeof *m);
    kfree(m);
    if (fcrypt_sys_moved) {
        fat32_sync();
        write_serial(PX_STRL3("[VAULT] system files sealed where they were "));
        write_serial_hex(fcrypt_sys_moved);
        write_serial(PX_STRL3("\n"));
    }
}

PX_LATE3 static int path_late(const char* path) {
    char p[FS_PATH_MAX];
    if (fs_path_join(NULL, path, p, sizeof p) < 0) return -1;
    static const char home[] __attribute__((section(".rodata.px"))) = "/HOME/";
    int sys = 0;                         // stage 65: a system file, unless the boot reads it
    if (__atomic_load_n(&skey_ok, __ATOMIC_ACQUIRE) && !sys_efi(p)) {
        int e = 1;
        while (p[e] && p[e] != '/') e++;
        sys = p[e] || fcrypt_sys_top(p + 1, e - 1) != 4 ? 2 : 0;
    }
    for (int i = 0; i < 6; i++) if (up(p[i]) != home[i]) return sys;
    int s = 6, e = s;
    while (p[e] && p[e] != '/') e++;
    if (e == s || p[e] != '/' || !p[e + 1]) return sys;   // /HOME itself, or a home folder
    int mine = 0;
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    if (fkey_ok && fhome_len == e) {
        mine = 1;
        for (int i = 0; i < e; i++) if (up(p[i]) != up(fhome[i])) { mine = 0; break; }
    }
    spin_unlock_irqrestore(&fr_lock, fl);
    if (mine) return 1;
    return users_home_keyed(p + s, e - s) ? -1 : sys;
}

PX_LATE3 static void lock_late3(void) {
    if (__atomic_load_n(&map_on, __ATOMIC_ACQUIRE)) map_write(1);   // stage 59: the session ends here
    hst_kick(4 | 8);                  // stage 62: the counter up, and the record closed
    hst_seen = 0;
    uint64_t fl = spin_lock_irqsave(&map_lock);
    __atomic_store_n(&map_on, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&fcrypt_map_due, 0, __ATOMIC_RELEASE);
    if (mtab) { crypto_wipe(mtab, mcap * sizeof(mrec_t)); kfree(mtab); }
    if (dtab) kfree(dtab);
    mtab = NULL; dtab = NULL;
    mcap = mcount = dcap = dcount = 0;
    crypto_wipe(hmap_key, sizeof hmap_key);
    spin_unlock_irqrestore(&map_lock, fl);
    fl = spin_lock_irqsave(&fr_lock);
    fent_t* t = ftab;
    uint32_t cap = fcap;
    int was = fkey_ok;
    ftab = NULL;
    fcap = 0;
    __atomic_store_n(&fcrypt_n, 0, __ATOMIC_RELEASE);
    // Stage 65: the system files' versions stay known (a new table, made
    // here under the lock, so no read finds them missing meanwhile)
    for (uint32_t i = 0; i < cap; i++) {
        if (!t[i].used || !(t[i].sealed & 2)) continue;
        if ((uint32_t)(fcrypt_n + 1) * 4 > fcap * 3 && !grow_locked()) break;
        fent_t* e = find_locked(t[i].cluster, 1);
        if (!e) break;
        *e = t[i];
        fcrypt_n++;
    }
    __atomic_store_n(&fcrypt_names, __atomic_load_n(&fcrypt_sys, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    __atomic_store_n(&fcrypt_home_names, 0, __ATOMIC_RELEASE);
    __atomic_fetch_add(&fhome_gen, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&fcrypt_legacy, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&fcrypt_v1names, 0, __ATOMIC_RELEASE);
    crypto_wipe(nmac, sizeof nmac);
    crypto_wipe(nenc, sizeof nenc);
    crypto_wipe(fkey, sizeof fkey);
    fkey_ok = 0;
    fhome[0] = 0;
    fhome_len = 0;
    __atomic_store_n(&hgen, 0, __ATOMIC_RELAXED);
    spin_unlock_irqrestore(&fr_lock, fl);
    ec_wipe();     // the plain names lookups remembered
    // Its decrypted copies leave the file cache (programs that still hold
    // one keep it until they let go: the user's programs end at logout)
    for (uint32_t i = 0; i < cap; i++) if (t[i].used && !(t[i].sealed & 2)) fcache_forget_cluster(t[i].cluster);
    if (t) { crypto_wipe(t, cap * sizeof(fent_t)); kfree(t); }
    if (was) {
        write_serial(PX_STRL("[VAULT] home closed, shared jobs "));
        write_serial_hex(fcrypt_crew_jobs);
        write_serial(PX_STRL(" chunks by other cores "));
        write_serial_hex(fcrypt_crew_chunks);
        write_serial(PX_STRL("\n"));
    }
}

// Stage 65: the bytes as on the disk (fat32_read_file opens system files itself)
PX_LATE3 static uint32_t read_file_late65(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    uint32_t n = fat32_read_file_raw(start_cluster, file_size, out);
    if (__builtin_expect(fcrypt_n, 0) && n == file_size && fcrypt_open_buf(start_cluster, n, out) < 0) {
        crypto_wipe(out, n);
        return 0;
    }
    return n;
}

// A known system file's version starts at cluster
PX_LATE3 int fcrypt_sys_version(uint32_t cluster) {
    fent_t e;
    return lookup(cluster, &e, NULL) && (e.sealed & 2);
}

// Stage 65: the open home's names show as plain names in listings only from
// here (the login scan before it reads the stored names; with the system key
// fcrypt_names is on all along)
PX_BSS_LATE11 int fcrypt_home_names;
PX_LATE3 static void names_on_late(void) {
    ec_wipe();     // names made with keys of an earlier home
    uint64_t fl = spin_lock_irqsave(&fr_lock);
    if (fkey_ok) {
        name_keys_make();
        __atomic_fetch_add(&fhome_gen, 1, __ATOMIC_ACQ_REL);
        __atomic_store_n(&fcrypt_names, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&fcrypt_home_names, 1, __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&fr_lock, fl);
}
