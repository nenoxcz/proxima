// users.c - user accounts (stage 53, User Hop)
//
// Until now every program and the console ran as user 0. Now the console can
// have accounts, like a Mac's: names with passwords, each with a home folder
// /HOME/<name>, the first one an administrator.
//
// - No account yet (a new machine): the console is open as root, as before,
//   so nothing has to be set up first. `useradd NAME` makes the first one.
// - Accounts exist: the console starts locked; `login NAME` asks for the
//   password. A user session is kept inside its home folder (the console's
//   file commands and every program it starts: apps are kept in
//   /HOME/<name>/APPS/<id>, tools that may use the whole disk in the home
//   folder), never has the stop or admin abilities, and gets app keys of its
//   own. `admin` (administrators only) asks for the password again and makes
//   the console root until `logout`; nobody logs in as root.
// - Passwords: Argon2id (Monocypher, already in the kernel for program
//   signatures), 8 MiB, 3 passes, 16 random bytes of salt each; checked in
//   constant time. Five wrong passwords lock the account for 30 seconds.
//   Typed passwords are never echoed, logged or kept: the buffer is wiped
//   after each use.
// - /SYSTEM/USERS keeps the names, uids, flags, salts and hashes: a
//   read-only, system, hidden file (only admin reads or changes it).
//
// The console runs commands in keyboard interrupt context, so the Argon2 work
// area (8 MiB) is mapped page by page into a window of the kernel heap's top
// slot, used once and unmapped; each hash gets a fresh stretch of addresses,
// so no core can hold a stale translation to pages given back.
#include <stdint.h>
#include <stddef.h>
#include "kstring.h"
#include "fatname.h"
#include "mm.h"
#include "sched.h"
#include "fat32.h"
#include "random.h"
#include "spinlock.h"
#include "px_cold.h"
#include "serial.h"
#include "harden.h"
#include "terminal.h"
#include "gui.h"
#include "users.h"
#include "fcrypt.h"
#include "app.h"
#include "consent.h"
#include "desk.h"
#include "../../third_party/monocypher/monocypher.h"

#define U_MAX 16
#define U_NAME 16
#define U_ADMIN 1
#define U_V2 2           // hash is the login verifier made from Argon2id (stage 54), not Argon2id itself
#define U_KEY 4          // wrap holds the home's file key (stage 54)
#define PW_MAX 64
#define PW_MIN 8
#define FAILS_LOCK 5
#define LOCK_MS 30000
#define A2_BLOCKS 8192      // 8 MiB
#define A2_PASSES 3

typedef struct {
    char name[U_NAME];
    uint32_t uid, flags;
    uint8_t salt[16], hash[32];
    uint8_t wrap[72];        // the file key, sealed: nonce 24, MAC 16, key 32 (stage 54)
    uint32_t fails;
    uint64_t until;          // locked until this uptime (ms)
} uent_t;

// On the disk: "PXUSERS2", the count, then 152 bytes a user (80 before
// stage 54, "PXUSERS1": still read, written as 2 at the next save)
#define REC1 80
#define REC 152

PX_BSS_LATE4 static uent_t utab[U_MAX];
PX_BSS_LATE4 static int ucount;
PX_BSS_LATE4 static int uloaded;
PX_BSS_LATE4 static spinlock_t ulock;
PX_BSS_LATE4 static int sess;             // the user logged in at the console, -1 none
PX_BSS_LATE4 static int elevated;         // that user went admin: the console is root now

// The password prompt
#define P_NONE 0
#define P_LOGIN 0x11      // sparse values: no jump table in .rodata
#define P_OLD 0x230
#define P_NEW1 0x4500
#define P_NEW2 0x67000
#define P_ADMIN 0x890000
PX_BSS_LATE4 static int pmode;
PX_BSS_LATE4 static int ptarget;          // user index; -1 for a user being added
PX_BSS_LATE4 static char pnew_name[U_NAME];
PX_BSS_LATE4 static uint32_t pnew_flags;
PX_BSS_LATE4 static char pbuf[PW_MAX + 1];
PX_BSS_LATE4 static int plen;
PX_BSS_LATE4 static char pfirst[PW_MAX + 1];
PX_BSS_LATE4 static int pfirst_len;
PX_BSS_LATE4 static uint64_t a2_next;     // next window offset for a work area
PX_BSS_LATE4 static int pforget;          // passwd NAME forget: a new file key for that user

#define A2_WINDOW 0xffff904000000000ULL   // same top-level slot as the heap (shared by every address space)

PX_COLD static int bdiff(const void* a, const void* b, size_t n) {
    const uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(x[i] ^ y[i]);
    return d != 0;
}

PX_COLD static int ulen(const char* s) { int n = 0; while (s[n]) n++; return n; }

PX_COLD static int ueq(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

PX_COLD static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

PX_COLD static void put_serial_name(const char* what, const char* name) {
    write_serial(PX_STR("[USER] "));
    write_serial(what);
    write_serial(PX_STR(" "));
    write_serial(name);
    write_serial(PX_STR("\n"));
}

// --- The table on the disk ----------------------------------------------------

PX_COLD static void session_none(void);
PX_COLD static void keyed_update(void);

PX_COLD static void users_load(void) {
    if (uloaded) return;
    uloaded = 1;
    sess = -1;                         // (bss: set here, before any use)
    fat32_info_t in;
    if (fat32_lookup(PX_STR("/SYSTEM/USERS"), &in, 0) != FSE_OK || in.size < 16 || in.size > 16 + U_MAX * REC) return;
    uint8_t* b = (uint8_t*)kmalloc(in.size);
    if (!b) return;
    int v2 = 0;
    if (fat32_read_file(in.cluster, in.size, b) == in.size
        && (!bdiff(b, PX_STR("PXUSERS1"), 8) || (v2 = !bdiff(b, PX_STR("PXUSERS2"), 8)))) {
        uint32_t n, rec = v2 ? REC : REC1;
        memcpy(&n, b + 8, 4);
        if (n <= U_MAX && 16 + n * rec <= in.size) {
            for (uint32_t i = 0; i < n; i++) {
                const uint8_t* r = b + 16 + i * rec;
                uent_t* u = &utab[i];
                memcpy(u->name, r, U_NAME);
                u->name[U_NAME - 1] = 0;
                memcpy(&u->uid, r + 16, 4);
                memcpy(&u->flags, r + 20, 4);
                memcpy(u->salt, r + 24, 16);
                memcpy(u->hash, r + 40, 32);
                if (v2) memcpy(u->wrap, r + 80, 72);
                else u->flags &= (uint32_t)~(U_V2 | U_KEY);
                u->fails = 0;
                u->until = 0;
            }
            ucount = (int)n;
        }
    }
    crypto_wipe(b, in.size);
    kfree(b);
    if (ucount) session_none();     // accounts: the console starts locked, with no abilities
    keyed_update();
}

PX_COLD static int users_save(void) {
    uint32_t size = 16 + (uint32_t)ucount * REC;
    uint8_t* b = (uint8_t*)kmalloc(size);
    if (!b) return 0;
    memset(b, 0, size);
    memcpy(b, PX_STR("PXUSERS2"), 8);
    uint32_t n = (uint32_t)ucount;
    memcpy(b + 8, &n, 4);
    for (int i = 0; i < ucount; i++) {
        uint8_t* r = b + 16 + i * REC;
        memcpy(r, utab[i].name, U_NAME);
        memcpy(r + 16, &utab[i].uid, 4);
        memcpy(r + 20, &utab[i].flags, 4);
        memcpy(r + 24, utab[i].salt, 16);
        memcpy(r + 40, utab[i].hash, 32);
        memcpy(r + 80, utab[i].wrap, 72);
    }
    int rc = fat32_mkdir(PX_STR("/SYSTEM"), FSW_ROOT);
    uint32_t fl = FSW_ROOT | FSW_ATTR_SET | ((uint32_t)(FAT_ATTR_RO | FAT_ATTR_SYS | FAT_ATTR_HIDDEN) << 24);
    rc = fat32_save(PX_STR("/SYSTEM/USERS"), b, size, fl);
    crypto_wipe(b, size);
    kfree(b);
    return rc == FSE_OK && fat32_sync();
}

// --- Passwords ----------------------------------------------------------------

// Argon2id of the password with this salt; 0 when there was no memory for it
// The page table entry of a window page (4 KB pages only: vmm_map_page)
PX_COLD static uint64_t* a2_pte(uint64_t v) {
    const uint64_t mask = 0x000FFFFFFFFFF000ULL;
    uint64_t* t = kernel_pml4;
    for (int sh = 39; sh >= 21; sh -= 9) {
        uint64_t e = t[(v >> sh) & 0x1FF];
        if (!(e & PTE_PRESENT)) return NULL;
        t = (uint64_t*)((e & mask) + HHDM_OFFSET);
    }
    uint64_t* e = &t[(v >> 12) & 0x1FF];
    return (*e & PTE_PRESENT) ? e : NULL;
}

PX_COLD static int pw_hash(const uint8_t salt[16], const char* pw, int len, uint8_t out[32]) {
    uint64_t base = A2_WINDOW + a2_next;
    a2_next += (uint64_t)A2_BLOCKS * 1024 + 0x200000;   // fresh addresses every time
    if (a2_next > 0x3000000000ULL) a2_next = 0;           // 192 GiB of them, then over again
    uint64_t pages = (uint64_t)A2_BLOCKS * 1024 / 4096;
    uint64_t got = 0;
    int ok = 1;
    for (; got < pages; got++) {
        void* p = pmm_alloc_page();
        if (!p) { ok = 0; break; }
        vmm_map_page(kernel_pml4, base + got * 4096, (uint64_t)p, PTE_PRESENT | PTE_WRITE | pte_nx);
    }
    if (ok) {
        // (constants in .rodata.px: nothing new in .rodata)
        static const crypto_argon2_config cfg __attribute__((section(".rodata.px"))) =
            { CRYPTO_ARGON2_ID, A2_BLOCKS, A2_PASSES, 1 };
        static const crypto_argon2_extras none __attribute__((section(".rodata.px"))) = { 0, 0, 0, 0 };
        crypto_argon2_inputs inp = { (const uint8_t*)pw, salt, (uint32_t)len, 16 };
        uint64_t t0 = sched_now_ms();
        crypto_argon2(out, 32, (void*)base, cfg, inp, none);
        write_serial(PX_STR("[USER] password hash (Argon2id, 8 MiB, 3 passes) ms "));
        write_serial_hex(sched_now_ms() - t0);
        write_serial(PX_STR("\n"));
    }
    // Wipe, unmap and give the pages back
    for (uint64_t i = 0; i < got; i++) {
        uint64_t v = base + i * 4096;
        uint64_t* e = a2_pte(v);
        if (!e) continue;
        uint64_t phys = *e & 0x000FFFFFFFFFF000ULL;
        memset((void*)v, 0, 4096);
        *e = 0;
        __asm__ volatile("invlpg (%0)" : : "r"(v) : "memory");
        pmm_free_page((void*)phys);
    }
    return ok;
}

// --- Who is who -------------------------------------------------------------

PX_COLD static int find_name(const char* name) {
    for (int i = 0; i < ucount; i++) {
        const char* a = utab[i].name;
        const char* b = name;
        while (*a && lower(*a) == lower(*b)) { a++; b++; }
        if (!*a && !*b) return i;
    }
    return -1;
}

PX_COLD static int find_uid(uint32_t uid) {
    for (int i = 0; i < ucount; i++) if (utab[i].uid == uid) return i;
    return -1;
}

PX_COLD static int home_of(int i, char* out, int cap) {
    int n = ulen(utab[i].name);
    if (6 + n + 1 > cap) return 0;
    memcpy(out, PX_STR("/HOME/"), 6);
    memcpy(out + 6, utab[i].name, (size_t)n + 1);
    return 6 + n;
}

PX_COLD int users_home(uint32_t uid, char* out, int cap) {
    if (uid == 0) return 0;
    uint64_t fl = spin_lock_irqsave(&ulock);     // a user's uid exists only after a login: loaded
    int i = find_uid(uid);
    int n = i >= 0 ? home_of(i, out, cap) : 0;
    spin_unlock_irqrestore(&ulock, fl);
    return n;
}

PX_COLD int users_any(void) {
    users_load();
    return ucount > 0;
}

// Stage 55: who answers an app's question at the console. 0 when it is
// locked; else *uid is the user logged in there (0 root) and *alt the uid
// its programs run as now (0 while that user went admin)
PX_COLD int users_asker(uint32_t* uid, uint32_t* alt) {
    users_load();
    if (ucount > 0 && sess < 0 && !elevated) return 0;
    *uid = sess >= 0 ? utab[sess].uid : 0;
    *alt = elevated ? 0 : *uid;
    return 1;
}

PX_COLD int users_locked(void) {
    users_load();
    return ucount > 0 && sess < 0 && !elevated;
}

PX_COLD int users_prompting(void) { return pmode != P_NONE; }

// A new session for user i (root while elevated)
PX_COLD static void session_user(int i) {
    char home[FS_PATH_MAX];
    home_of(i, home, sizeof home);
    terminal_set_session(utab[i].uid, CAP_USER, home);
}

PX_COLD static void session_none(void) {
    sess = -1;
    elevated = 0;
    terminal_set_session(0, 0, PX_STR("/HOME"));   // locked: nothing but login
}

// Name rules: 1-15 of a-z 0-9 - _, starting with a letter
PX_COLD static int name_ok(const char* s) {
    int n = 0;
    for (; s[n]; n++) {
        char c = lower(s[n]);
        int letter = c >= 'a' && c <= 'z';
        if (!letter && !(c >= '0' && c <= '9') && c != '-' && c != '_') return 0;
        if (n == 0 && !letter) return 0;
    }
    return n >= 1 && n < U_NAME && !ueq(s, PX_STR("root"));
}

// The console is root now: no accounts yet, or an administrator went admin
PX_COLD static int console_is_root(void) {
    return ucount == 0 ? sess < 0 : elevated;
}

PX_COLD static void wipe_prompt(void) {
    crypto_wipe(pbuf, sizeof pbuf);
    crypto_wipe(pfirst, sizeof pfirst);
    plen = 0;
    pfirst_len = 0;
}

PX_COLD static void ask(int mode, const char* text) {
    pmode = mode;
    plen = 0;
    terminal_puts(text);
}

// --- Keys (stage 54) --------------------------------------------------------------
// A = Argon2id(password, salt), never stored. The login verifier is
// BLAKE2b keyed by A; the home key is sealed (XChaCha20-Poly1305) with a
// key made from another BLAKE2b of A, the uid and the machine key, so the
// disk alone (with a TPM) gives no way to try passwords against the files.
PX_COLD static void kdf(const uint8_t key[32], const char* label, uint8_t out[32]) {
    crypto_blake2b_keyed(out, 32, key, 32, (const uint8_t*)label, (size_t)ulen(label) + 1);
}

PX_COLD static int kek_of(int i, const uint8_t a[32], uint8_t kek[32]) {
    uint8_t m[36];
    kdf(a, PX_STR("proxima home wrap v1"), m);
    memcpy(m + 32, &utab[i].uid, 4);
    int ok = app_machine_kdf(PX_STR("proxima home kek v1"), m, sizeof m, kek);
    crypto_wipe(m, sizeof m);
    return ok;
}

PX_COLD static void wrap_ad(int i, uint8_t ad[20]) {
    memcpy(ad, utab[i].name, 16);
    memcpy(ad + 16, &utab[i].uid, 4);
}

PX_COLD static int key_wrap(int i, const uint8_t a[32], const uint8_t fk[32]) {
    uint8_t kek[32], ad[20];
    if (!kek_of(i, a, kek)) return 0;
    wrap_ad(i, ad);
    random_bytes(utab[i].wrap, 24);
    crypto_aead_lock(utab[i].wrap + 40, utab[i].wrap + 24, kek, utab[i].wrap, ad, 20, fk, 32);
    crypto_wipe(kek, sizeof kek);
    utab[i].flags |= U_KEY;
    return 1;
}

PX_COLD static int key_unwrap(int i, const uint8_t a[32], uint8_t fk[32]) {
    uint8_t kek[32], ad[20];
    if (!(utab[i].flags & U_KEY) || !kek_of(i, a, kek)) return 0;
    wrap_ad(i, ad);
    int ok = crypto_aead_unlock(fk, utab[i].wrap + 24, kek, utab[i].wrap, ad, 20, utab[i].wrap + 40, 32) == 0;
    crypto_wipe(kek, sizeof kek);
    return ok;
}

// The password is user i's: 1, and a := Argon2id of it (for the keys)
PX_COLD static int pw_check_a(int i, const char* pw, int len, uint8_t a[32]) {
    if (!pw_hash(utab[i].salt, pw, len, a)) return 0;
    uint8_t v[32];
    if (utab[i].flags & U_V2) kdf(a, PX_STR("proxima login v2"), v);
    else memcpy(v, a, 32);
    int ok = crypto_verify32(v, utab[i].hash) == 0;
    crypto_wipe(v, sizeof v);
    if (!ok) crypto_wipe(a, 32);
    return ok;
}

PX_COLD static int pw_check(int i, const char* pw, int len) {
    uint8_t a[32];
    int ok = pw_check_a(i, pw, len, a);
    crypto_wipe(a, sizeof a);
    return ok;
}

// A wrong password for user i: counted, five lock the account a while
PX_COLD static void pw_wrong(int i) {
    if (++utab[i].fails >= FAILS_LOCK) {
        utab[i].fails = 0;
        utab[i].until = sched_now_ms() + LOCK_MS;
        terminal_puts(PX_STR("Wrong password. Too many tries: the account is locked for 30 seconds.\n"));
        put_serial_name(PX_STR("locked"), utab[i].name);
    } else {
        terminal_puts(PX_STR("Wrong password.\n"));
    }
}

PX_COLD static int locked_now(int i) {
    uint64_t now = sched_now_ms();
    if (utab[i].until > now) {
        terminal_puts(PX_STR("This account is locked for a few seconds after too many wrong passwords.\n"));
        return 1;
    }
    return 0;
}

// Sets user i's password (salt, verifier) and seals the home key with it:
// fk, or a new key when fk is NULL. 0 (nothing changed) when there is no
// memory, no disk, or a key to keep but no machine key to seal it with.
PX_COLD static int pw_set(int i, const char* pw, int len, const uint8_t* fk) {
    uent_t keep = utab[i];
    uint8_t a[32], nk[32];
    random_bytes(utab[i].salt, 16);
    int ok = pw_hash(utab[i].salt, pw, len, a);
    if (ok) {
        kdf(a, PX_STR("proxima login v2"), utab[i].hash);
        utab[i].flags |= U_V2;
        if (!fk) { random_bytes(nk, 32); fk = nk; }
        if (!key_wrap(i, a, fk)) {
            // no machine key this start: a key that exists can't be kept, a new one waits
            if (keep.flags & U_KEY) ok = 0;
            else utab[i].flags &= (uint32_t)~U_KEY;
        }
    }
    crypto_wipe(a, sizeof a);
    crypto_wipe(nk, sizeof nk);
    if (ok) ok = users_save();
    if (!ok) utab[i] = keep;
    crypto_wipe(&keep, sizeof keep);
    keyed_update();
    return ok;
}

PX_LATE3 static void keyed_update_late(void);
// stage 65: the body is keyed_update_late (.pxl_text3); this stub keeps the old size here
PX_COLD static void keyed_update(void) {
    PX_FILL(49);
    keyed_update_late();
}

PX_COLD int users_home_keyed(const char* name, int len) {
    int r = 0;
    uint64_t fl = spin_lock_irqsave(&ulock);
    for (int k = 0; k < ucount && !r; k++) {
        if (!(utab[k].flags & U_KEY) || ulen(utab[k].name) != len) continue;
        int same = 1;
        for (int j = 0; j < len; j++) if (lower(name[j]) != utab[k].name[j]) { same = 0; break; }
        r = same;
    }
    spin_unlock_irqrestore(&ulock, fl);
    return r;
}

PX_LATE3 static void users_ready_late(void);
// stage 65: the body is users_ready_late (.pxl_text3); same size here
PX_COLD void users_fs_ready(void) { users_ready_late(); }

// Login: open user i's home (a: Argon2id of the password just checked)
PX_COLD static void home_open(int i, const uint8_t a[32]) {
    char home[FS_PATH_MAX];
    home_of(i, home, sizeof home);
    uint8_t fk[32];
    int dirty = 0;
    if (!(utab[i].flags & U_V2)) {                // an older entry: the verifier from now on
        kdf(a, PX_STR("proxima login v2"), utab[i].hash);
        utab[i].flags |= U_V2;
        dirty = 1;
    }
    if (utab[i].flags & U_KEY) {
        if (key_unwrap(i, a, fk)) fcrypt_unlock(home, fk);
        else terminal_puts(PX_STR("Your home folder's key can't be opened on this start (no machine key): its files stay locked.\n"));
    } else {
        random_bytes(fk, 32);
        if (key_wrap(i, a, fk)) {
            dirty = 1;
            fcrypt_unlock(home, fk);
            terminal_puts(PX_STR("Home folder encryption is on: from now on files saved there are encrypted.\n"));
        }
    }
    crypto_wipe(fk, sizeof fk);
    if (dirty && !users_save()) terminal_puts(PX_STR("Could not save the account change.\n"));
    keyed_update();
}

// Logout: the user's programs end, the home key is wiped
PX_COLD static void home_close(uint32_t uid) {
    PX_BSS_LATE4 static sched_info_t info[16];
    for (int round = 0; round < 8; round++) {
        int n = sched_snapshot(info, 16), any = 0;
        for (int k = 0; k < n; k++) if (info[k].uid == uid && sched_kill_side((int)info[k].id)) any = 1;
        if (!any) break;
    }
    fcrypt_lock();
}

PX_COLD static void prompt_done(void) {
    int mode = pmode;
    pmode = P_NONE;
    pbuf[plen] = 0;
    terminal_putc('\n');
    if (mode == P_LOGIN && ptarget < 0) {
        // no such name: as long and the same answer as a wrong password
        uint8_t salt[16] = { 0 }, h[32];
        pw_hash(salt, pbuf, plen, h);
        crypto_wipe(h, sizeof h);
        terminal_puts(PX_STR("Wrong password.\n"));
        write_serial(PX_STR("[USER] login refused\n"));
    } else if (mode == P_LOGIN) {
        int i = ptarget;
        uint8_t a[32];
        if (pw_check_a(i, pbuf, plen, a)) {
            utab[i].fails = 0;
            sess = i;
            elevated = 0;
            session_user(i);
            terminal_puts(PX_STR("Logged in as ")); terminal_puts(utab[i].name);
            terminal_puts(PX_STR(". Home folder: /HOME/")); terminal_puts(utab[i].name); terminal_putc('\n');
            put_serial_name(PX_STR("login"), utab[i].name);
            home_open(i, a);
            crypto_wipe(a, sizeof a);
        } else {
            pw_wrong(i);
            put_serial_name(PX_STR("login refused"), utab[i].name);
        }
    } else if (mode == P_ADMIN) {
        int i = ptarget;
        if (pw_check(i, pbuf, plen)) {
            utab[i].fails = 0;
            elevated = 1;
            terminal_set_session(0, CAP_ALL, PX_STR(""));
            terminal_puts(PX_STR("Administrator (root) until logout.\n"));
            put_serial_name(PX_STR("admin"), utab[i].name);
        } else {
            pw_wrong(i);
            put_serial_name(PX_STR("admin refused"), utab[i].name);
        }
    } else if (mode == P_OLD) {
        if (pw_check(ptarget, pbuf, plen)) {
            wipe_prompt();
            ask(P_NEW1, PX_STR("New password: "));
            return;
        }
        pw_wrong(ptarget);
    } else if (mode == P_NEW1) {
        if (plen < PW_MIN) {
            terminal_puts(PX_STR("At least 8 characters. Nothing changed.\n"));
        } else {
            memcpy(pfirst, pbuf, (size_t)plen + 1);
            pfirst_len = plen;
            crypto_wipe(pbuf, sizeof pbuf);
            ask(P_NEW2, PX_STR("Again: "));
            return;
        }
    } else if (mode == P_NEW2) {
        if (plen != pfirst_len || bdiff(pbuf, pfirst, (size_t)plen)) {
            terminal_puts(PX_STR("The two do not match. Nothing changed.\n"));
        } else if (ptarget < 0) {
            // A new user
            if (ucount >= U_MAX) {
                terminal_puts(PX_STR("No room for more users.\n"));
            } else {
                uint32_t uid = USER_UID_FIRST;
                for (int k = 0; k < ucount; k++) if (utab[k].uid >= uid) uid = utab[k].uid + 1;
                uent_t* u = &utab[ucount];
                memset(u, 0, sizeof *u);
                memcpy(u->name, pnew_name, U_NAME);
                u->uid = uid;
                u->flags = pnew_flags;
                int first = ucount == 0;
                if (first && sess < 0) elevated = 1;   // the open console stays root until logout
                uint64_t fl = spin_lock_irqsave(&ulock);
                ucount++;
                spin_unlock_irqrestore(&ulock, fl);
                if (!pw_set(ucount - 1, pbuf, plen, NULL)) {
                    fl = spin_lock_irqsave(&ulock);
                    ucount--;
                    memset(u, 0, sizeof *u);
                    spin_unlock_irqrestore(&ulock, fl);
                    terminal_puts(PX_STR("Could not save the user (disk or memory). Nothing changed.\n"));
                } else {
                    char home[FS_PATH_MAX];
                    home_of(ucount - 1, home, sizeof home);
                    fat32_mkdir(PX_STR("/HOME"), FSW_ROOT);
                    fat32_mkdir(home, FSW_ROOT);
                    fat32_sync();
                    terminal_puts(PX_STR("Added ")); terminal_puts(u->name);
                    terminal_puts(u->flags & U_ADMIN ? PX_STR(" (administrator), home folder ") : PX_STR(", home folder "));
                    terminal_puts(home); terminal_putc('\n');
                    if (first) terminal_puts(PX_STR("Accounts are on: after logout, and from the next start, the console asks to log in (login NAME).\n"));
                    put_serial_name(PX_STR("added"), u->name);
                }
            }
        } else {
            uint8_t fk[32];
            const uint8_t* keep = NULL;
            int okk = 1;
            if (ptarget == sess && (utab[ptarget].flags & U_KEY)) {
                if (fcrypt_key(fk)) keep = fk;
                else okk = 0;          // its key isn't open this start: it can't be moved to the new password
            } else if (!pforget && (utab[ptarget].flags & U_KEY)) {
                okk = 0;
            }
            if (!okk) {
                terminal_puts(PX_STR("Nothing changed: the home folder's key is not open now.\n"));
            } else if (pw_set(ptarget, pbuf, plen, keep)) {
                if (pforget) fcrypt_map_forget(utab[ptarget].name);   // stage 59: a new key, a new map
                terminal_puts(PX_STR("Password changed.\n"));
                put_serial_name(PX_STR("password changed"), utab[ptarget].name);
            } else {
                terminal_puts(PX_STR("Could not save it. Nothing changed.\n"));
            }
            crypto_wipe(fk, sizeof fk);
        }
    }
    pforget = 0;
    wipe_prompt();
    terminal_puts(PX_STR("proxima> "));
}

PX_COLD int users_eat_char(char c) {
    if (pmode == P_NONE) return 0;
    if (c == '\n') {
        prompt_done();
    } else if (c == '\b') {
        if (plen > 0) pbuf[--plen] = 0;
    } else if (c == 27) {                       // Esc: give up
        pmode = P_NONE;
        wipe_prompt();
        terminal_puts(PX_STR("\nproxima> "));
    } else if (plen < PW_MAX && (unsigned char)c >= 32) {
        pbuf[plen++] = c;
    }
    return 1;
}

// --- The commands ---------------------------------------------------------------

PX_COLD static void word(const char** a, char* out, int cap) {
    const char* p = *a;
    while (*p == ' ') p++;
    int n = 0;
    while (*p && *p != ' ' && n < cap - 1) out[n++] = *p++;
    while (*p && *p != ' ') p++;
    out[n] = 0;
    *a = p;
}

PX_COLD static int c_login(const char* arg) {
    char name[U_NAME + 8];
    word(&arg, name, sizeof name);
    if (!ucount) { terminal_puts(PX_STR("There are no users yet: the console is open (useradd NAME makes one).\n")); return 0; }
    if (!name[0]) { terminal_puts(PX_STR("Usage: login NAME\n")); return 0; }
    int i = find_name(name);
    if (i < 0) {
        // the same answer and the same prompt as for a wrong password: no telling which names exist
        ptarget = -2;
        ask(P_LOGIN, PX_STR("Password: "));
        return 1;
    }
    if (locked_now(i)) return 0;
    ptarget = i;
    ask(P_LOGIN, PX_STR("Password: "));
    return 1;
}

PX_COLD static int c_logout(void) {
    if (!ucount) { terminal_puts(PX_STR("There are no users: the console stays open.\n")); return 1; }
    if (elevated && sess >= 0) {
        elevated = 0;
        session_user(sess);
        terminal_puts(PX_STR("Back to ")); terminal_puts(utab[sess].name); terminal_puts(PX_STR(".\n"));
        return 1;
    }
    if (sess >= 0) put_serial_name(PX_STR("logout"), utab[sess].name);
    uint32_t uid = sess >= 0 ? utab[sess].uid : 0;
    session_none();
    if (uid) home_close(uid);
    terminal_puts(PX_STR("Logged out. login NAME to go on.\n"));
    return 1;
}

PX_COLD static int c_useradd(const char* arg) {
    if (!console_is_root()) { terminal_puts(PX_STR("Not allowed: only an administrator (admin) adds users.\n")); return 0; }
    char name[U_NAME + 8], opt[16];
    word(&arg, name, sizeof name);
    word(&arg, opt, sizeof opt);
    if (!name_ok(name)) { terminal_puts(PX_STR("Usage: useradd NAME [admin]  (a letter, then letters, digits, - or _; at most 15)\n")); return 0; }
    if (find_name(name) >= 0) { terminal_puts(PX_STR("That user is there already.\n")); return 0; }
    memset(pnew_name, 0, sizeof pnew_name);
    for (int k = 0; name[k]; k++) pnew_name[k] = lower(name[k]);
    pnew_flags = (ucount == 0 || ueq(opt, PX_STR("admin"))) ? U_ADMIN : 0;   // the first user is an administrator
    ptarget = -1;
    ask(P_NEW1, PX_STR("Password for the new user: "));
    return 1;
}

PX_COLD static int c_passwd(const char* arg) {
    char name[U_NAME + 8];
    word(&arg, name, sizeof name);
    int i = name[0] ? find_name(name) : sess;
    if (i < 0) { terminal_puts(name[0] ? PX_STR("No such user.\n") : PX_STR("Usage: passwd NAME\n")); return 0; }
    if (i == sess && !elevated) {
        if (locked_now(i)) return 0;
        ptarget = i;
        ask(P_OLD, PX_STR("Current password: "));
        return 1;
    }
    if (!console_is_root()) { terminal_puts(PX_STR("Not allowed: only an administrator changes another user's password.\n")); return 0; }
    char opt[16];
    word(&arg, opt, sizeof opt);
    pforget = 0;
    if ((utab[i].flags & U_KEY) && i != sess) {
        if (!ueq(opt, PX_STR("forget"))) {
            terminal_puts(PX_STR("This home folder is encrypted with a key only its user's password opens. A new password\n"
                                 "from here makes the files there unreadable for good. To go on: passwd "));
            terminal_puts(utab[i].name); terminal_puts(PX_STR(" forget\n"));
            return 0;
        }
        pforget = 1;
    }
    ptarget = i;
    ask(P_NEW1, PX_STR("New password: "));
    return 1;
}

PX_COLD static int c_userdel(const char* arg) {
    if (!console_is_root()) { terminal_puts(PX_STR("Not allowed: only an administrator removes users.\n")); return 0; }
    char name[U_NAME + 8];
    word(&arg, name, sizeof name);
    int i = find_name(name);
    if (i < 0) { terminal_puts(PX_STR("No such user.\n")); return 0; }
    if (i == sess) { terminal_puts(PX_STR("Not the user who is logged in.\n")); return 0; }
    put_serial_name(PX_STR("removed"), utab[i].name);
    fcrypt_map_forget(utab[i].name);     // stage 59: its home's map
    uint32_t gone_uid = utab[i].uid;
    uint64_t fl = spin_lock_irqsave(&ulock);
    for (int k = i; k < ucount - 1; k++) utab[k] = utab[k + 1];
    ucount--;
    memset(&utab[ucount], 0, sizeof utab[ucount]);
    spin_unlock_irqrestore(&ulock, fl);
    if (sess > i) sess--;
    keyed_update();
    consent_forget_uid(gone_uid);
    if (!users_save()) { terminal_puts(PX_STR("Could not save the change.\n")); return 0; }
    terminal_puts(PX_STR("Removed. Its home folder is still there (its encrypted files can't be read any more).\n"));
    return 1;
}

PX_COLD static int c_users(void) {
    if (!ucount) { terminal_puts(PX_STR("No users: the console is open as root.\n")); return 1; }
    for (int i = 0; i < ucount; i++) {
        terminal_puts(utab[i].name);
        terminal_puts(utab[i].flags & U_ADMIN ? PX_STR("  administrator") : PX_STR("  user"));
        if (i == sess) terminal_puts(elevated ? PX_STR("  (logged in, admin now)") : PX_STR("  (logged in)"));
        terminal_putc('\n');
    }
    return 1;
}

PX_COLD static int c_admin(void) {
    if (sess < 0) { terminal_puts(ucount ? PX_STR("Log in first.\n") : PX_STR("The console is root already.\n")); return 0; }
    if (elevated) { terminal_puts(PX_STR("Administrator already (logout to go back).\n")); return 1; }
    if (!(utab[sess].flags & U_ADMIN)) {
        terminal_puts(PX_STR("Not allowed: ")); terminal_puts(utab[sess].name); terminal_puts(PX_STR(" is not an administrator.\n"));
        put_serial_name(PX_STR("admin refused (not an administrator)"), utab[sess].name);
        return 0;
    }
    if (locked_now(sess)) return 0;
    ptarget = sess;
    ask(P_ADMIN, PX_STR("Your password: "));
    return 1;
}

PX_COLD int users_cmd(const char* cmd, const char* arg) {
    int r = -1;
    users_load();
    if (ueq(cmd, PX_STR("login"))) r = c_login(arg);
    else if (ueq(cmd, PX_STR("logout"))) r = c_logout();
    else if (ueq(cmd, PX_STR("useradd"))) r = c_useradd(arg);
    else if (ueq(cmd, PX_STR("passwd"))) r = c_passwd(arg);
    else if (ueq(cmd, PX_STR("userdel"))) r = c_userdel(arg);
    else if (ueq(cmd, PX_STR("users"))) r = c_users();
    else if (ueq(cmd, PX_STR("admin"))) r = c_admin();
    return r;
}

// --- The keys -------------------------------------------------------------------

// A whole line typed at the console, before the shell sees it: the account
// commands, su while accounts are on, a bare cd (home), and anything at all
// while the console is locked. 1 when it was taken.
PX_COLD static int users_line(const char* line) {
    char cmd[16];
    const char* a = line;
    word(&a, cmd, sizeof cmd);
    while (*a == ' ') a++;
    if (!cmd[0]) return 0;
    if (ueq(cmd, PX_STR("consent")) && !users_locked()) {   // stage 55: kept app decisions
        terminal_putc('\n');
        write_serial(PX_STR("[Term] > ")); write_serial(line); write_serial(PX_STR("\n"));
        consent_cmd(a);
        return 1;
    }
    if (ueq(cmd, PX_STR("vault")) && !users_locked()) {     // stage 59: the home check
        terminal_putc('\n');
        write_serial(PX_STR("[Term] > ")); write_serial(line); write_serial(PX_STR("\n"));
        fcrypt_vault_cmd(a);
        return 1;
    }
    int acct = ueq(cmd, PX_STR("login")) || ueq(cmd, PX_STR("logout")) || ueq(cmd, PX_STR("useradd"))
            || ueq(cmd, PX_STR("passwd")) || ueq(cmd, PX_STR("userdel")) || ueq(cmd, PX_STR("users"))
            || ueq(cmd, PX_STR("admin"));
    if (!acct && !users_locked()) return 0;       // the shell's own (su refuses in terminal.c)
    terminal_putc('\n');
    write_serial(PX_STR("[Term] > ")); write_serial(line); write_serial(PX_STR("\n"));
    if (acct) users_cmd(cmd, a);
    else terminal_puts(PX_STR("Locked: log in first (login NAME).\n"));
    return 1;
}

PX_COLD void users_key(char c) {
    if (users_eat_char(c)) { graphics_compose(); return; }   // a password: no echo, no log
    if (c == '\n' && users_line(terminal_line())) {
        terminal_line_taken(!users_prompting());
        return;
    }
    terminal_on_char(c);
}

// Stage 65: the system key (and the system files' versions) before the
// accounts load; a disk whose accounts are sealed but that this start can't
// open (no TPM, or a boot path it does not trust) keeps the console shut:
// one account that no password opens, so nobody is root. Then /SYSTEM's
// files from before stage 65 are sealed.
PX_LATE3 static void users_ready_late(void) {
    fcrypt_sys_start();
    users_load();
    if (!ucount && fcrypt_sys_locked()) {
        memset(&utab[0], 0, sizeof utab[0]);
        memcpy(utab[0].name, PX_STRL3("(locked)"), 9);
        utab[0].uid = 0xFFFFFFFFu;
        ucount = 1;
        session_none();
        terminal_puts(PX_STRL3("The system files are sealed, and this start has no machine key (the TPM did not open it): the console stays locked.\n"));
    }
    fcrypt_sys_migrate();
}

// Stage 65: the system files keep the encrypted saves on with no keyed user
PX_LATE3 static void keyed_update_late(void) {
    int any = 0;
    for (int k = 0; k < ucount; k++) if (utab[k].flags & U_KEY) any = 1;
    fcrypt_set_on(any || __atomic_load_n(&fcrypt_sys, __ATOMIC_ACQUIRE));
}

// Stage 68: what the desktop's lock screen shows (DESK_INFO): the accounts'
// names, who is logged in at the console, whether it waits for a password
PX_LATE5 void users_desk_info(px_desk_info_t* d) {
    d->users = (uint32_t)ucount;
    d->locked = ucount > 0 && sess < 0 && !elevated;
    d->prompting = pmode != P_NONE;
    // names are at most 15 letters and a NUL (U_NAME == DESK_NAME)
    for (int i = 0; i < ucount && i < 4; i++) memcpy(d->names[i], utab[i].name, DESK_NAME);
    if (sess >= 0) {
        memcpy(d->session, utab[sess].name, DESK_NAME);
        d->session_uid = utab[sess].uid;
    }
}
