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
#include "../../third_party/monocypher/monocypher.h"

#define U_MAX 16
#define U_NAME 16
#define U_ADMIN 1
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
    uint32_t fails;
    uint64_t until;          // locked until this uptime (ms)
} uent_t;

// On the disk: "PXUSERS1", the count, then 80 bytes a user
#define REC 80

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

PX_COLD static void users_load(void) {
    if (uloaded) return;
    uloaded = 1;
    sess = -1;                         // (bss: set here, before any use)
    fat32_info_t in;
    if (fat32_lookup(PX_STR("/SYSTEM/USERS"), &in, 0) != FSE_OK || in.size < 16 || in.size > 16 + U_MAX * REC) return;
    uint8_t* b = (uint8_t*)kmalloc(in.size);
    if (!b) return;
    if (fat32_read_file(in.cluster, in.size, b) == in.size && !bdiff(b, PX_STR("PXUSERS1"), 8)) {
        uint32_t n;
        memcpy(&n, b + 8, 4);
        if (n <= U_MAX && 16 + n * REC <= in.size) {
            for (uint32_t i = 0; i < n; i++) {
                const uint8_t* r = b + 16 + i * REC;
                uent_t* u = &utab[i];
                memcpy(u->name, r, U_NAME);
                u->name[U_NAME - 1] = 0;
                memcpy(&u->uid, r + 16, 4);
                memcpy(&u->flags, r + 20, 4);
                memcpy(u->salt, r + 24, 16);
                memcpy(u->hash, r + 40, 32);
                u->fails = 0;
                u->until = 0;
            }
            ucount = (int)n;
        }
    }
    crypto_wipe(b, in.size);
    kfree(b);
    if (ucount) session_none();     // accounts: the console starts locked, with no abilities
}

PX_COLD static int users_save(void) {
    uint32_t size = 16 + (uint32_t)ucount * REC;
    uint8_t* b = (uint8_t*)kmalloc(size);
    if (!b) return 0;
    memset(b, 0, size);
    memcpy(b, PX_STR("PXUSERS1"), 8);
    uint32_t n = (uint32_t)ucount;
    memcpy(b + 8, &n, 4);
    for (int i = 0; i < ucount; i++) {
        uint8_t* r = b + 16 + i * REC;
        memcpy(r, utab[i].name, U_NAME);
        memcpy(r + 16, &utab[i].uid, 4);
        memcpy(r + 20, &utab[i].flags, 4);
        memcpy(r + 24, utab[i].salt, 16);
        memcpy(r + 40, utab[i].hash, 32);
    }
    int rc = fat32_mkdir(PX_STR("/SYSTEM"), FSW_ROOT);
    uint32_t fl = FSW_ROOT | FSW_ATTR_SET | ((uint32_t)(FAT_ATTR_RO | FAT_ATTR_SYS | FAT_ATTR_HIDDEN) << 24);
    rc = fat32_write_file(PX_STR("/SYSTEM/USERS"), b, size, fl);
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

PX_COLD static int pw_check(int i, const char* pw, int len) {
    uint8_t h[32];
    if (!pw_hash(utab[i].salt, pw, len, h)) return 0;
    int ok = crypto_verify32(h, utab[i].hash) == 0;
    crypto_wipe(h, sizeof h);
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

// Sets user i's password (salt and hash) and saves the table
PX_COLD static int pw_set(int i, const char* pw, int len) {
    random_bytes(utab[i].salt, 16);
    if (!pw_hash(utab[i].salt, pw, len, utab[i].hash)) return 0;
    return users_save();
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
        if (pw_check(i, pbuf, plen)) {
            utab[i].fails = 0;
            sess = i;
            elevated = 0;
            session_user(i);
            terminal_puts(PX_STR("Logged in as ")); terminal_puts(utab[i].name);
            terminal_puts(PX_STR(". Home folder: /HOME/")); terminal_puts(utab[i].name); terminal_putc('\n');
            put_serial_name(PX_STR("login"), utab[i].name);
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
                if (!pw_set(ucount - 1, pbuf, plen)) {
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
            if (pw_set(ptarget, pbuf, plen)) {
                terminal_puts(PX_STR("Password changed.\n"));
                put_serial_name(PX_STR("password changed"), utab[ptarget].name);
            } else {
                terminal_puts(PX_STR("Could not save it. Nothing changed.\n"));
            }
        }
    }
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
    session_none();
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
    uint64_t fl = spin_lock_irqsave(&ulock);
    for (int k = i; k < ucount - 1; k++) utab[k] = utab[k + 1];
    ucount--;
    memset(&utab[ucount], 0, sizeof utab[ucount]);
    spin_unlock_irqrestore(&ulock, fl);
    if (sess > i) sess--;
    if (!users_save()) { terminal_puts(PX_STR("Could not save the change.\n")); return 0; }
    terminal_puts(PX_STR("Removed. Its home folder is still there.\n"));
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
