// appsig.c - Sign Hop (stage 44): who a program is.
//
// A program file may end with a signature block (include/appsig.h): its app
// id, the abilities it may have (entitlements), the BLAKE2b-512 digest of the
// rest of the file, and an Ed25519 signature over all of that by a key this
// kernel trusts (the build's key, from keys/dev.key; build/gen/px_keys.h).
// Since stage 46 programs carry a hash per 4 KB page instead (version 2):
// the digest covers that table, and each page is checked on first use.
// Before a program runs, spawn_elf_process hands the file to app_verify:
//
//  - no block: it runs, but unsigned: kept in /APPS/UNSIGNED with nothing
//    but reading and writing files there and starting the programs there
//    (stage 72; handle.c, app_finish);
//  - a block that doesn't check out (any byte of the file changed, the block
//    changed, an unknown signer): it does not run at all;
//  - a good block: it runs as that app, with at most its entitlements, in
//    its own folder /APPS/<id> unless it is a system tool (APP_ENT_FS_ALL).
//
// App keys: SYS_APP_KEY gives a signed app a 32-byte key derived from the
// machine key, its identity (signer key + app id) and a context string. Two
// apps never get the same key, so what one seals with it (its secrets, its
// browser cookies) another can read off the disk but not open. The machine
// key is made from the kernel's random generator the first time it is asked
// for and kept in a reserved sector of the partition (fat32_key_sector_io),
// which no path reaches. Until the TPM step (SECURITY_PLAN step 5), someone
// holding the disk itself can read it.
//
// All of it is cold: it runs once per program start or app-key call.
#include <stdint.h>
#include <stddef.h>
#include "kstring.h"
#include "mm.h"
#include "sched.h"
#include "syscall.h"
#include "serial.h"
#include "fat32.h"
#include "fatname.h"
#include "random.h"
#include "spinlock.h"
#include "px_cold.h"
#include "app.h"
#include "users.h"
#include "fcache.h"
#include "tpm.h"
#include "monocypher.h"
#include "optional/monocypher-ed25519.h"
#include "px_keys.h"            // build/gen: px_trusted_keys[], PX_TRUSTED_N

// --- Checking a program ------------------------------------------------------

PX_SIDE static int same(const void* a, const void* b, size_t n) {
    const uint8_t* x = (const uint8_t*)a;
    const uint8_t* y = (const uint8_t*)b;
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return 0;
    return 1;
}

PX_SIDE static size_t slen(const char* s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

PX_SIDE static int id_ok(const char* id) {
    int n = 0;
    for (; n < PXSIG_ID_MAX && id[n]; n++) {
        char c = id[n];
        int alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!alnum && !(n && (c == '.' || c == '-' || c == '_'))) return 0;
    }
    if (n == 0 || n >= PXSIG_ID_MAX) return 0;
    for (int i = n; i < PXSIG_ID_MAX; i++) if (id[i]) return 0;   // the rest is NULs
    // "unsigned" names the folder of unsigned programs
    return !(n == 8 && same(id, PX_STR("unsigned"), 8));
}

PX_SIDE static int key_trusted(const uint8_t k[32]) {
    for (int i = 0; i < PX_TRUSTED_N; i++)
        if (!crypto_verify32(k, px_trusted_keys[i])) return 1;
    return 0;
}

PX_SIDE static int refuse(const char* why) {
    write_serial(PX_STR("[APP] refused: "));
    write_serial(why);
    write_serial(PX_STR("\n"));
    return -1;
}

// Programs already checked. Hashing the whole file was most of the cost of a
// start (11 MB vkdemo: 38 -> 300 M cycles under QEMU), so the verdict is kept
// with the cached file it was made from: a cache entry's pages never change
// after it is filled (a rewritten file is a new entry), and holding a
// reference to it keeps its address from going to another file. The last 8
// signed programs stay pinned this way.
#define VC_N 8
typedef struct { const fcache_file_t* fc; appid_t a; uint64_t last; uint8_t* ok; } vcent_t;
PX_BSS_LATE2 static vcent_t* vc;                // VC_N of them, made on first use (kept out of .bss)
PX_BSS_LATE2 static uint64_t vc_clock;
PX_BSS_LATE2 static spinlock_t vc_lock;

PX_SIDE static appid_t* vc_find(const fcache_file_t* fc) {
    appid_t* a = NULL;
    if (!fc || !__atomic_load_n(&vc, __ATOMIC_ACQUIRE)) return NULL;
    uint64_t fl = spin_lock_irqsave(&vc_lock);
    for (int i = 0; i < VC_N; i++) {
        if (vc[i].fc != fc) continue;
        a = (appid_t*)kmalloc(sizeof *a);
        if (a) { *a = vc[i].a; vc[i].last = ++vc_clock; }
        break;
    }
    spin_unlock_irqrestore(&vc_lock, fl);
    return a;
}

PX_SIDE static void vc_keep(const fcache_file_t* fc, const appid_t* a) {
    if (!fc || fc->size == 0) return;
    if (!__atomic_load_n(&vc, __ATOMIC_ACQUIRE)) {
        vcent_t* t = (vcent_t*)kmalloc(VC_N * sizeof *t);
        if (!t) return;
        memset(t, 0, VC_N * sizeof *t);
        vcent_t* none = NULL;
        if (!__atomic_compare_exchange_n(&vc, &none, t, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) kfree(t);
    }
    // Version 2: which pages have been found good, one bit each
    uint8_t* ok = NULL;
    if (a->pages) {
        ok = (uint8_t*)kmalloc((a->pages + 7) / 8);
        if (!ok) return;
        memset(ok, 0, (a->pages + 7) / 8);
    }
    fcache_hold(fc);
    const fcache_file_t* old = NULL;
    uint8_t* old_ok = NULL;
    uint64_t fl = spin_lock_irqsave(&vc_lock);
    int v = 0;
    for (int i = 0; i < VC_N; i++) {
        if (vc[i].fc == fc) { v = -1; break; }               // another core was quicker
        if (vc[i].last < vc[v].last) v = i;
    }
    if (v >= 0) {
        old = vc[v].fc;
        old_ok = vc[v].ok;
        vc[v].fc = fc;
        vc[v].a = *a;
        vc[v].ok = ok;
        vc[v].last = ++vc_clock;
    } else {
        old = fc;
        old_ok = ok;
    }
    spin_unlock_irqrestore(&vc_lock, fl);
    kfree(old_ok);
    fcache_put(old);
}

// --- Version 2: a hash per page (stage 46) -----------------------------------
//
// Hashing all of an 11 MB program before its first instruction was most of
// its first start. With a hash per page in the signed table, the start checks
// only the signature and the table (32 bytes a page), and each page is
// checked when it is first used: the pages the loader copies (headers,
// writable data) at start, the shared read-only ones (code, constants) on
// their first page fault. A changed page never reaches the program: the
// fault that would map it stops the program instead. Pages found good are
// remembered with the cached file, so a second start maps them at once.

PX_SIDE static int fc_read(void* ctx, uint64_t off, void* dst, uint64_t len) {
    const fcache_file_t* fc = (const fcache_file_t*)ctx;
    if (off > fc->size || len > fc->size - off) return 0;
    return fcache_copy(fc, (uint32_t)off, dst, (uint32_t)len) == len;
}

// ok bit of page idx in the cached file's entry: get (set 0) or set (set 1)
PX_SIDE static int vc_bit(const fcache_file_t* fc, uint32_t idx, int set) {
    int r = 0;
    if (!fc || !__atomic_load_n(&vc, __ATOMIC_ACQUIRE)) return 0;
    uint64_t fl = spin_lock_irqsave(&vc_lock);
    for (int i = 0; i < VC_N; i++) {
        if (vc[i].fc != fc) continue;
        if (vc[i].ok && idx < vc[i].a.pages) {
            if (set) vc[i].ok[idx / 8] |= (uint8_t)(1u << (idx % 8));
            r = (vc[i].ok[idx / 8] >> (idx % 8)) & 1;
        }
        break;
    }
    spin_unlock_irqrestore(&vc_lock, fl);
    return r;
}

PX_SIDE int app_page_verify(const void* cached, app_read_fn rd, void* ctx, const appid_t* a,
                            uint32_t idx, const uint8_t* page) {
    const fcache_file_t* fc = (const fcache_file_t*)cached;
    if (!a || idx >= a->pages) return 0;
    if (vc_bit(fc, idx, 0)) return 1;
    uint8_t want[PXSIG_PAGE_HASH], got[PXSIG_PAGE_HASH];
    if (!rd(ctx, a->table_off + (uint64_t)idx * PXSIG_PAGE_HASH, want, sizeof want)) return 0;
    crypto_blake2b(got, sizeof got, page, PXSIG_PAGE);
    if (crypto_verify32(got, want)) {
        write_serial(PX_STR("[APP] page changed after signing: "));
        write_serial_hex(idx);
        write_serial(PX_STR("\n"));
        return 0;
    }
    vc_bit(fc, idx, 1);
    return 1;
}

PX_SIDE uint8_t* app_pages_known(const void* cached, const appid_t* a) {
    const fcache_file_t* fc = (const fcache_file_t*)cached;
    uint32_t n = (a->pages + 7) / 8;
    uint8_t* b = (uint8_t*)kmalloc(n ? n : 1);
    if (!b) return NULL;
    memset(b, 0, n ? n : 1);
    if (!fc || !n || !__atomic_load_n(&vc, __ATOMIC_ACQUIRE)) return b;
    uint64_t fl = spin_lock_irqsave(&vc_lock);
    for (int i = 0; i < VC_N; i++) {
        if (vc[i].fc != fc) continue;
        if (vc[i].ok && vc[i].a.pages == a->pages) memcpy(b, vc[i].ok, n);
        break;
    }
    spin_unlock_irqrestore(&vc_lock, fl);
    return b;
}

#define PTE_ADDR_BITS 0x000FFFFFFFFFF000ULL

PX_SIDE int app_exe_fault(process_t* cur, uint64_t va, int write, int exec) {
    if (write || va >= 0x0000800000000000ULL) return 0;
    process_t* g = proc_group(cur);
    const fcache_file_t* fc = g ? g->exe_fc : NULL;
    if (!fc) return 0;
    // The faulting address space's own tables (no tables made on the way)
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    uint64_t* t = (uint64_t*)((cr3 & PTE_ADDR_BITS) + HHDM_OFFSET);
    for (int level = 3; level >= 1; level--) {
        uint64_t e = t[(va >> (12 + 9 * level)) & 0x1FF];
        if (!(e & PTE_PRESENT) || (e & PTE_HUGE)) return 0;
        t = (uint64_t*)((e & PTE_ADDR_BITS) + HHDM_OFFSET);
    }
    uint64_t* pte = &t[(va >> 12) & 0x1FF];
    uint64_t e = __atomic_load_n(pte, __ATOMIC_ACQUIRE);
    if (e & PTE_PRESENT) return (e & PTE_USER) && !(exec && (e & PTE_NX));   // another thread was first
    if ((e & (PTE_LAZY | PTE_SHARED | PTE_USER)) != (PTE_LAZY | PTE_SHARED | PTE_USER)) return 0;
    if (exec && (e & PTE_NX)) return 0;
    uint64_t idx = (e & PTE_ADDR_BITS) >> 12;
    appid_t* a = app_of(g);
    if (!a || idx >= a->pages || idx >= fc->npages) return 0;
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t t0 = ((uint64_t)hi << 32) | lo;
    if (!app_page_verify(fc, fc_read, (void*)fc, a, (uint32_t)idx,
                         (const uint8_t*)(fc->phys[idx] + HHDM_OFFSET))) {
        write_serial(PX_STR("[APP] stopped: "));
        write_serial(a->id);
        write_serial(PX_STR("\n"));
        return 0;
    }
    uint64_t now = fc->phys[idx] | PTE_PRESENT | PTE_USER | PTE_SHARED | (e & PTE_NX);
    __atomic_compare_exchange_n(pte, &e, now, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    __atomic_add_fetch(&a->late_pages, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&a->late_cycles, (((uint64_t)hi << 32) | lo) - t0, __ATOMIC_RELAXED);
    return 1;
}

PX_SIDE int app_verify(app_read_fn rd, void* ctx, uint32_t size, const void* cached, appid_t** out) {
    const fcache_file_t* fc = (const fcache_file_t*)cached;
    *out = vc_find(fc);
    if (*out) return 0;
    if (size < PXSIG_SIZE + 64) return 0;
    pxsig_t s;
    if (!rd(ctx, size - PXSIG_SIZE, &s, sizeof s)) return refuse(PX_STR("unreadable"));
    if (!same(s.magic, PX_STR(PXSIG_MAGIC), 8)) return 0;              // unsigned
    // Version 1: digest of the whole body. Version 2: body in whole pages,
    // a hash per page after it, digest of that table (stage 46)
    uint64_t pages = 0, dlen = s.body_len;
    if (s.version == 2 && s.body_len && s.body_len % PXSIG_PAGE == 0 && s.body_len < size) {
        pages = s.body_len / PXSIG_PAGE;
        dlen = pages * PXSIG_PAGE_HASH;
    }
    if (s.size != PXSIG_SIZE || s.flags || !id_ok(s.id) ||
        !(s.version == 1 ? s.body_len == (uint64_t)size - PXSIG_SIZE
                         : pages && s.body_len + dlen == (uint64_t)size - PXSIG_SIZE))
        return refuse(PX_STR("bad signature block"));
    if (!key_trusted(s.key)) return refuse(PX_STR("signer not trusted"));

    // The digest of the body (v1) or of the page table (v2), 2 KB at a time
    uint8_t buf[2048];
    crypto_blake2b_ctx h;
    crypto_blake2b_init(&h, 64);
    uint64_t base = pages ? s.body_len : 0;
    for (uint64_t off = 0; off < dlen;) {
        uint64_t n = dlen - off;
        if (n > sizeof buf) n = sizeof buf;
        if (!rd(ctx, base + off, buf, n)) return refuse(PX_STR("unreadable"));
        crypto_blake2b_update(&h, buf, (size_t)n);
        off += n;
    }
    uint8_t d[64];
    crypto_blake2b_final(&h, d);
    if (crypto_verify64(d, s.digest)) return refuse(PX_STR("file changed after signing"));
    if (crypto_ed25519_check(s.sig, s.key, (const uint8_t*)&s, PXSIG_SIGNED))
        return refuse(PX_STR("bad signature"));

    appid_t* a = (appid_t*)kmalloc(sizeof *a);
    if (!a) return refuse(PX_STR("no memory"));
    memset(a, 0, sizeof *a);
    a->ent = s.ent;
    memcpy(a->id, s.id, sizeof a->id);
    a->pages = (uint32_t)pages;
    a->table_off = pages ? s.body_len : 0;
    crypto_blake2b_ctx k;
    crypto_blake2b_init(&k, 32);
    crypto_blake2b_update(&k, s.key, 32);
    crypto_blake2b_update(&k, (const uint8_t*)s.id, sizeof s.id);
    crypto_blake2b_final(&k, a->idh);
    vc_keep(fc, a);
    *out = a;
    return 0;
}

PX_SIDE void app_home(const appid_t* a, char* out) {
    memcpy(out, PX_STR("/APPS/"), 6);
    const char* id = a ? a->id : PX_STR("UNSIGNED");
    size_t n = slen(id);
    memcpy(out + 6, id, n + 1);
}

PX_COLD void app_home_uid(const appid_t* a, uint32_t uid, char* out) {
    int h = users_home(uid, out, FS_PATH_MAX - PXSIG_ID_MAX - 8);
    app_home(a, out + h);
}

// --- Which process is which app ----------------------------------------------

typedef struct aent { struct aent* next; process_t* p; appid_t* a; } aent_t;
PX_BSS_LATE2 static aent_t* app_list;
PX_BSS_LATE2 static spinlock_t app_lock;

PX_SIDE int app_attach(process_t* p, appid_t* a) {
    aent_t* e = (aent_t*)kmalloc(sizeof *e);
    if (!e) { kfree(a); return -1; }
    e->p = p;
    e->a = a;
    uint64_t fl = spin_lock_irqsave(&app_lock);
    e->next = app_list;
    app_list = e;
    spin_unlock_irqrestore(&app_lock, fl);
    return 0;
}

PX_SIDE appid_t* app_of(process_t* p) {
    appid_t* a = NULL;
    uint64_t fl = spin_lock_irqsave(&app_lock);
    for (aent_t* e = app_list; e; e = e->next) if (e->p == p) { a = e->a; break; }
    spin_unlock_irqrestore(&app_lock, fl);
    return a;
}

PX_SIDE void app_forget(process_t* p) {
    aent_t* gone = NULL;
    uint64_t fl = spin_lock_irqsave(&app_lock);
    for (aent_t** pp = &app_list; *pp; pp = &(*pp)->next)
        if ((*pp)->p == p) { gone = *pp; *pp = gone->next; break; }
    spin_unlock_irqrestore(&app_lock, fl);
    if (gone && gone->a->late_pages) {
        write_serial(PX_STR("[APP] "));
        write_serial(gone->a->id);
        write_serial(PX_STR(" pages checked on first touch "));
        write_serial_hex(gone->a->late_pages);
        write_serial(PX_STR(" in cycles "));
        write_serial_hex(gone->a->late_cycles);
        write_serial(PX_STR("\n"));
    }
    if (gone) { kfree(gone->a); kfree(gone); }
}

// --- The machine key ---------------------------------------------------------

// The key sector holds either
//   "PXMKEY01", the key, BLAKE2b-128 of those 40 bytes          (no TPM)
//   "PXMKEY02", length, the key sealed by the TPM, BLAKE2b-128    (stage 45)
// With a TPM the key itself is never on the disk: it comes out of the TPM
// only while the boot chain is the one it was sealed to (tpm.c), and once
// it is out PCR 8 is extended again so nothing later in the boot can ask.
// A sector sealed to another boot chain is left alone (no app keys then):
// making a new key would throw away every app's secrets for good.
PX_BSS_LATE2 static uint8_t mkey[32];
PX_BSS_LATE2 static int mkey_state;      // 0 not yet, 1 ready, 2 being loaded, -1 none

PX_SIDE static int sector_write_check(uint8_t* sec, uint32_t used) {
    uint8_t* want = (uint8_t*)kmalloc(512);
    if (!want) return 0;
    memcpy(want, sec, 512);
    int ok = fat32_key_sector_io(sec, 1);
    if (ok) {
        memset(sec, 0, 512);
        ok = fat32_key_sector_io(sec, 0) && same(sec, want, used);
    }
    crypto_wipe(want, 512);
    kfree(want);
    return ok;
}

// sec := the sealed form of mkey (0 when the TPM won't seal)
PX_SIDE static int sector_sealed(uint8_t* sec) {
    uint32_t n = 0;
    memset(sec, 0, 512);
    if (tpm_seal(mkey, sec + 10, 512 - 10 - 16, &n)) return 0;
    memcpy(sec, PX_STR("PXMKEY02"), 8);
    sec[8] = (uint8_t)(n >> 8);
    sec[9] = (uint8_t)n;
    crypto_blake2b(sec + 10 + n, 16, sec, 10 + n);
    return (int)(10 + n + 16);
}

PX_SIDE static int mkey_load(void) {
    void* pg = pmm_alloc_zeroed();
    if (!pg) return -1;
    uint8_t* sec = (uint8_t*)((uint64_t)pg + HHDM_OFFSET);
    uint8_t sum[16];
    int ok = -1;
    int tpm = tpm_ready();
    if (!fat32_key_sector_io(sec, 0)) {
        write_serial(PX_STR("[APP] no machine key sector\n"));
    } else if (same(sec, PX_STR("PXMKEY02"), 8)) {
        uint32_t n = ((uint32_t)sec[8] << 8) | sec[9];
        if (n > 512 - 10 - 16) {
            write_serial(PX_STR("[APP] machine key sector damaged\n"));
        } else {
            crypto_blake2b(sum, 16, sec, 10 + n);
            if (crypto_verify16(sum, sec + 10 + n)) write_serial(PX_STR("[APP] machine key sector damaged\n"));
            else if (!tpm) write_serial(PX_STR("[APP] machine key is sealed to a TPM that is not here\n"));
            else if (tpm_unseal(sec + 10, n, mkey) == 0) { ok = 1; write_serial(PX_STR("[APP] machine key from the TPM\n")); }
            else write_serial(PX_STR("[APP] the TPM keeps the machine key: no app keys this boot\n"));
        }
    } else if (same(sec, PX_STR("PXMKEY01"), 8)) {
        crypto_blake2b(sum, 16, sec, 40);
        if (crypto_verify16(sum, sec + 40)) {
            write_serial(PX_STR("[APP] machine key sector damaged\n"));
        } else {
            memcpy(mkey, sec + 8, 32);
            ok = 1;
            // A TPM now: the key moves into it and leaves the disk
            int used = tpm ? sector_sealed(sec) : 0;
            if (used && sector_write_check(sec, (uint32_t)used))
                write_serial(PX_STR("[APP] machine key sealed into the TPM, plain copy gone\n"));
        }
    } else {
        int empty = 1;
        for (int i = 0; i < 512; i++) if (sec[i]) { empty = 0; break; }
        if (!empty) {
            // someone else's data: leave it alone
            write_serial(PX_STR("[APP] machine key sector in use by something else\n"));
        } else {
            random_bytes(mkey, 32);
            int used = tpm ? sector_sealed(sec) : 0;
            if (!used) {
                memset(sec, 0, 512);
                memcpy(sec, PX_STR("PXMKEY01"), 8);
                memcpy(sec + 8, mkey, 32);
                crypto_blake2b(sec + 40, 16, sec, 40);
                used = 56;
            }
            if (sector_write_check(sec, (uint32_t)used)) {
                ok = 1;
                write_serial(tpm ? PX_STR("[APP] new machine key, sealed into the TPM\n")
                                 : PX_STR("[APP] new machine key (no TPM: kept in the key sector)\n"));
            } else {
                crypto_wipe(mkey, 32);
            }
        }
    }
    if (tpm) tpm_cap();
    crypto_wipe(sec, 512);
    pmm_free_page(pg);
    return ok;
}

// 1 when mkey holds the key
PX_SIDE static int mkey_ready(void) {
    for (;;) {
        int st = __atomic_load_n(&mkey_state, __ATOMIC_ACQUIRE);
        if (st == 1 || st == -1) return st == 1;
        int zero = 0;
        if (st == 0 && __atomic_compare_exchange_n(&mkey_state, &zero, 2, 0,
                                                   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            int r = mkey_load();
            __atomic_store_n(&mkey_state, r == 1 ? 1 : -1, __ATOMIC_RELEASE);
            return r == 1;
        }
        sched_wait_side(1);     // another core is loading it
    }
}

// Stage 54: out := BLAKE2b keyed by the machine key over label (with its
// NUL) and in; 0 when there is no machine key this start
PX_COLD int app_machine_kdf(const char* label, const uint8_t* in, uint32_t n, uint8_t out[32]) {
    if (!mkey_ready()) return 0;
    crypto_blake2b_ctx h;
    crypto_blake2b_keyed_init(&h, 32, mkey, 32);
    crypto_blake2b_update(&h, (const uint8_t*)label, slen(label) + 1);
    crypto_blake2b_update(&h, in, n);
    crypto_blake2b_final(&h, out);
    return 1;
}

// --- Calls ---------------------------------------------------------------------

PX_SIDE long app_sys_info(process_t* g, uint64_t ubuf) {
    px_appinfo_t in;
    memset(&in, 0, sizeof in);
    appid_t* a = app_of(g);
    if (a) {
        in.is_signed = 1;
        in.ent = a->ent;
        memcpy(in.id, a->id, sizeof in.id);
    }
    char home[FS_PATH_MAX];
    app_home_uid(a, g->uid, home);
    size_t n = slen(home);
    if (n >= sizeof in.home) return -PX_EINVAL;
    memcpy(in.home, home, n + 1);
    if (!user_range_ok(ubuf, sizeof in, 1)) return -PX_EINVAL;
    memcpy((void*)ubuf, &in, sizeof in);
    return 0;
}

PX_SIDE long app_sys_key(process_t* g, uint64_t uctx, uint64_t n, uint64_t uout) {
    appid_t* a = app_of(g);
    if (!a) { g->denied++; return -PX_EPERM; }        // no identity, no key
    if (n > APP_KEY_CTX_MAX || !user_range_ok(uctx, n, 0) || !user_range_ok(uout, 32, 1))
        return -PX_EINVAL;
    uint8_t c[APP_KEY_CTX_MAX];
    memcpy(c, (const void*)uctx, (size_t)n);
    if (!mkey_ready()) return -PX_EIO;
    uint8_t k[32];
    uint8_t len[4] = { (uint8_t)n, 0, 0, 0 };
    crypto_blake2b_ctx h;
    crypto_blake2b_keyed_init(&h, 32, mkey, 32);
    crypto_blake2b_update(&h, (const uint8_t*)PX_STR("proxima app key v1"), 19);   // with its NUL
    crypto_blake2b_update(&h, a->idh, 32);
    if (g->uid) {                       // stage 53: each user's own keys (root's stay as they were)
        uint8_t u[8] = { 'u', 'i', 'd', 0, (uint8_t)g->uid, (uint8_t)(g->uid >> 8), (uint8_t)(g->uid >> 16), (uint8_t)(g->uid >> 24) };
        crypto_blake2b_update(&h, u, 8);
    }
    crypto_blake2b_update(&h, len, 4);
    crypto_blake2b_update(&h, c, (size_t)n);
    crypto_blake2b_final(&h, k);
    memcpy((void*)uout, k, 32);
    crypto_wipe(k, sizeof k);
    return 0;
}
