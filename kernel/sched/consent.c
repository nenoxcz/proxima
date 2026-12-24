// consent.c - Ask Hop (stage 55): an app asks before it gets more.
//
// A signed app gets only what its entitlements name, kept in its own folder
// (stages 44-53). Some of what it may be entitled to should still wait for
// the person at the machine, the way macOS asks before an app reads your
// Documents, records the screen or (here) goes on the network:
//
//  - the network: an app entitled to "net" starts without it; its first
//    network call asks (the gate's refusal path, so a call it may already
//    make never comes here), or it asks up front with SYS_ASK;
//  - a device: keys, pointer, screen. Before, only `run +keys` at the
//    console could hand one out; now an app entitled to "keys", "mouse" or
//    "screen" may ask (SYS_ASK) and gets the device handle on a yes;
//  - a folder outside its own: SYS_ASK names it, and a yes gives a folder
//    handle (read, or read and write), like a file picker would. The app
//    never gets the disk: only that folder, and it can't hand it on.
//
// The question shows at the console ("[ASK] ..."), and the next key
// answers: y yes this time, a always, n no this time, d never. Keys typed
// in the first half second after it shows are dropped (a key meant for
// something else must not answer it), every key goes to the question while
// it is up (not to the shell or to a program that has the keys), and no
// answer in 60 seconds is a no. Only the person logged in at the console is
// asked, and only for their own programs: a locked console, or another
// user's program, gets a no without a question. System tools (fs-all) are
// not asked about the network or folders; they have the disk anyway. They
// are asked about devices like everyone.
//
// Always and never are kept in /SYSTEM/CONSENT (read-only to programs), per
// user and per app (its identity hash: the signer's key and its id, so a
// program signed by someone else under the same id is a different app),
// with a BLAKE2b MAC under the machine key: a changed file is not believed
// (everything is asked again). `consent` at the console lists them,
// `consent forget N` / `consent forget all` takes them back. The screen is
// never kept as "always": that question comes every time.
//
// Nothing here is on a hot path: it all sits in the cold segment.
#include <stdint.h>
#include <stddef.h>
#include "kstring.h"
#include "mm.h"
#include "sched.h"
#include "fat32.h"
#include "spinlock.h"
#include "px_cold.h"
#include "serial.h"
#include "terminal.h"
#include "headless.h"
#include "users.h"
#include "app.h"
#include "handle.h"
#include "consent.h"
#include "../../third_party/monocypher/monocypher.h"

#define C_MAX     64          // kept decisions
#define C_REC     192
#define C_PATH    88
#define C_WAIT_MS 60000       // no answer: no
#define C_GUARD   500         // keys this soon after the question are dropped

typedef struct {
    uint32_t uid;
    uint8_t kind, dec;        // ASK_*, 1 always / 2 never
    uint16_t arg;             // folder: H_READ | H_WRITE; device: its kind
    uint8_t idh[32];
    char id[64];
    char path[C_PATH];
} crec_t;
_Static_assert(sizeof(crec_t) == C_REC, "consent record size");

PX_BSS_LATE4 static crec_t ctab[C_MAX];
PX_BSS_LATE4 static int ccount;
PX_BSS_LATE4 static int cloaded;           // 0 not yet, 2 being read, 1 read
PX_BSS_LATE4 static spinlock_t clock_;
PX_BSS_LATE4 static spinlock_t cask_lock;  // one question at a time
PX_BSS_LATE4 volatile uint32_t consent_asking;
PX_BSS_LATE4 static volatile int canswer;  // 0 none yet, else the key
PX_BSS_LATE4 static uint64_t cshown;       // when the question showed
PX_BSS_LATE4 static uint32_t cnokeep;      // this question can't be kept (screen, long path)

PX_COLD static int cdiff(const void* a, const void* b, size_t n) {
    const uint8_t* x = (const uint8_t*)a;
    const uint8_t* y = (const uint8_t*)b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= x[i] ^ y[i];
    return d;
}

PX_COLD static int clen(const char* s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

PX_COLD static int ceq(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

// The console text goes to the screen's terminal, and to the serial line
// (a headless console is the serial line: once there)
PX_COLD static void say(const char* s) {
    if (!headless_is_on()) terminal_post(s);
    write_serial(s);
}

// --- The file ---------------------------------------------------------------------

PX_COLD static void cmac(const uint8_t* b, uint32_t n, uint8_t out[32], int* have) {
    *have = app_machine_kdf(PX_STR("proxima consent v1"), b, n, out);
    if (!*have) memset(out, 0, 32);
}

// Read once, the first time it is needed (no lock held: it reads the disk)
PX_COLD static void cload(void) {
    int z = 0;
    if (__atomic_load_n(&cloaded, __ATOMIC_ACQUIRE) == 1) return;
    if (!__atomic_compare_exchange_n(&cloaded, &z, 2, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        // another core reads it (bounded: a key's interrupt may have come in on top of the reader)
        for (long i = 0; i < 50000000 && __atomic_load_n(&cloaded, __ATOMIC_ACQUIRE) != 1; i++) __builtin_ia32_pause();
        return;
    }
    fat32_info_t in;
    uint8_t* b = NULL;
    if (fat32_lookup(PX_STR("/SYSTEM/CONSENT"), &in, 0) == FSE_OK && in.size >= 48 && in.size <= 16 + C_MAX * C_REC + 32)
        b = (uint8_t*)kmalloc(in.size);
    if (b && fat32_read_file(in.cluster, in.size, b) == in.size && !cdiff(b, PX_STR("PXCONS01"), 8)) {
        uint32_t n;
        memcpy(&n, b + 8, 4);
        uint32_t body = 16 + n * C_REC;
        uint8_t m[32];
        int have;
        if (n <= C_MAX && body + 32 == in.size) {
            cmac(b, body, m, &have);
            if (!cdiff(m, b + body, 32)) {
                uint64_t fl = spin_lock_irqsave(&clock_);
                memcpy(ctab, b + 16, n * C_REC);
                ccount = (int)n;
                spin_unlock_irqrestore(&clock_, fl);
            } else {
                write_serial(PX_STR("[ASK] /SYSTEM/CONSENT was changed outside the system: not believed\n"));
            }
        }
    }
    kfree(b);
    __atomic_store_n(&cloaded, 1, __ATOMIC_RELEASE);
}

// Written whole after every change (no lock held: it writes the disk)
PX_COLD static int csave(void) {
    uint32_t size = 16 + C_MAX * C_REC + 32;
    uint8_t* b = (uint8_t*)kmalloc(size);
    if (!b) return 0;
    memset(b, 0, size);
    memcpy(b, PX_STR("PXCONS01"), 8);
    uint64_t fl = spin_lock_irqsave(&clock_);
    uint32_t n = (uint32_t)ccount;
    memcpy(b + 16, ctab, n * C_REC);
    spin_unlock_irqrestore(&clock_, fl);
    memcpy(b + 8, &n, 4);
    uint32_t body = 16 + n * C_REC;
    int have;
    cmac(b, body, b + body, &have);
    fat32_mkdir(PX_STR("/SYSTEM"), FSW_ROOT);
    uint32_t wf = FSW_ROOT | FSW_ATTR_SET | ((uint32_t)(FAT_ATTR_RO | FAT_ATTR_SYS | FAT_ATTR_HIDDEN) << 24);
    int rc = fat32_save(PX_STR("/SYSTEM/CONSENT"), b, body + 32, wf);
    kfree(b);
    return rc == FSE_OK && fat32_sync();
}

// --- Decisions --------------------------------------------------------------------

// Folders: a kept yes for /A covers /A/B, and for read and write covers read
PX_COLD static int under_path(const char* top, const char* p) {
    int n = clen(top);
    if (n == 0) return 1;
    for (int i = 0; i < n; i++) if (top[i] != p[i]) return 0;
    return p[n] == 0 || p[n] == '/';
}

PX_COLD static int matches(const crec_t* r, uint32_t uid, const appid_t* a, int kind, const char* path, uint32_t arg) {
    if (r->uid != uid || r->kind != kind || cdiff(r->idh, a->idh, 32)) return 0;
    if (kind == ASK_DEV) return r->arg == arg;
    if (kind == ASK_DIR) {
        if (r->dec == 1) return (arg & ~(uint32_t)r->arg) == 0 && under_path(r->path, path);
        return ceq(r->path, path);              // a no is for that folder only
    }
    return 1;
}

PX_COLD int consent_lookup(uint32_t uid, const appid_t* a, int kind, const char* path, uint32_t arg) {
    if (!a) return 0;
    cload();
    uint64_t fl = spin_lock_irqsave(&clock_);
    int d = 0;
    for (int i = 0; i < ccount && !d; i++)
        if (matches(&ctab[i], uid, a, kind, path, arg)) d = ctab[i].dec == 1 ? 1 : -1;
    spin_unlock_irqrestore(&clock_, fl);
    return d;
}

PX_COLD static void keep(uint32_t uid, const appid_t* a, int kind, const char* path, uint32_t arg, int yes) {
    cload();
    uint64_t fl = spin_lock_irqsave(&clock_);
    int i = 0;
    for (; i < ccount; i++) {
        crec_t* r = &ctab[i];
        if (r->uid == uid && r->kind == kind && !cdiff(r->idh, a->idh, 32) && r->arg == arg
            && (kind != ASK_DIR || ceq(r->path, path))) break;   // the same question: replaced
    }
    if (i == ccount) {
        if (ccount == C_MAX) {                  // full: the oldest goes
            for (int k = 1; k < C_MAX; k++) ctab[k - 1] = ctab[k];
            ccount--;
            i = ccount;
        }
        ccount++;
    }
    crec_t* r = &ctab[i];
    memset(r, 0, sizeof *r);
    r->uid = uid;
    r->kind = (uint8_t)kind;
    r->dec = yes ? 1 : 2;
    r->arg = (uint16_t)arg;
    memcpy(r->idh, a->idh, 32);
    int n = clen(a->id);
    if (n > 63) n = 63;
    memcpy(r->id, a->id, (size_t)n);
    if (path) memcpy(r->path, path, (size_t)clen(path));
    spin_unlock_irqrestore(&clock_, fl);
    if (!csave()) write_serial(PX_STR("[ASK] could not save the decision\n"));
}

// --- The question -----------------------------------------------------------------

PX_COLD static void say_what(int kind, const char* path, uint32_t arg) {
    if (kind == ASK_NET) say(PX_STR("the network"));
    else if (kind == ASK_DEV)
        say(arg == DEV_KEYS ? PX_STR("the keys you type")
          : arg == DEV_POINTER ? PX_STR("the mouse")
          : PX_STR("what the screen shows (it could read anything on it)"));
    else {
        say(PX_STR("the folder "));
        say(path[0] ? path : PX_STR("/"));
        say(arg & H_WRITE ? PX_STR(" (read and change its files)") : PX_STR(" (read its files)"));
    }
}

PX_COLD int consent_ask(process_t* g, const appid_t* a, int kind, const char* path, uint32_t arg) {
    if (!a) return 0;
    int d = consent_lookup(g->uid, a, kind, path, arg);
    if (d) {
        write_serial(d > 0 ? PX_STR("[ASK] kept yes: ") : PX_STR("[ASK] kept no: "));
        write_serial(a->id);
        write_serial(PX_STR("\n"));
        return d > 0;
    }
    uint32_t who, alt;
    if (!users_asker(&who, &alt) || (g->uid != who && g->uid != alt)) {
        write_serial(PX_STR("[ASK] nobody to ask for "));
        write_serial(a->id);
        write_serial(PX_STR(": no\n"));
        return 0;
    }
    // one question at a time: the others wait their turn (or for their end)
    uint64_t until = sched_now_ms() + C_WAIT_MS;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&cask_lock);
        int mine = !consent_asking;
        if (mine) {
            canswer = 0;
            cshown = sched_now_ms();
            cnokeep = (kind == ASK_DEV && arg == DEV_SCREEN) || (path && clen(path) >= C_PATH);
            __atomic_store_n(&consent_asking, 1, __ATOMIC_RELEASE);
        }
        spin_unlock_irqrestore(&cask_lock, fl);
        if (mine) break;
        process_t* me = current_process;
        if (me->killed || g->killed || sched_now_ms() >= until) return 0;
        me->in_sys = 1;
        sched_wait_side(10);
    }
    say(PX_STR("\n[ASK] "));
    say(a->id);
    say(PX_STR(" wants "));
    say_what(kind, path, arg);
    say(cnokeep ? PX_STR(".\n[ASK] y = yes this time, n = no\n")
                : PX_STR(".\n[ASK] y = yes this time, a = always, n = no this time, d = never\n"));
    int ans = 0;
    until = sched_now_ms() + C_WAIT_MS;
    for (;;) {
        ans = __atomic_load_n(&canswer, __ATOMIC_ACQUIRE);
        if (ans) break;
        process_t* me = current_process;
        if (me->killed || g->killed || sched_now_ms() >= until) break;
        me->in_sys = 1;
        sched_wait_side(10);
    }
    uint64_t fl = spin_lock_irqsave(&cask_lock);
    __atomic_store_n(&consent_asking, 0, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&cask_lock, fl);
    int yes = ans == 'y' || ans == 'a';
    say(yes ? PX_STR("[ASK] allowed: ") : PX_STR("[ASK] refused: "));
    say(a->id);
    say(ans == 'a' ? PX_STR(" (always)\n") : ans == 'd' ? PX_STR(" (never)\n")
      : ans ? PX_STR(" (this time)\n") : PX_STR(" (no answer)\n"));
    if (ans == 'a' || ans == 'd') keep(g->uid, a, kind, path, arg, ans == 'a');
    return yes;
}

// Every key while a question is up: the answer, or dropped
PX_COLD int consent_key(char c) {
    if (!__atomic_load_n(&consent_asking, __ATOMIC_ACQUIRE)) return 0;
    if (canswer) return 1;
    if (sched_now_ms() - cshown < C_GUARD) return 1;   // too soon: meant for something else
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (c == 0x1B) c = 'n';
    if (c == 'y' || c == 'n' || (!cnokeep && (c == 'a' || c == 'd'))) {
        __atomic_store_n(&canswer, (int)c, __ATOMIC_RELEASE);
        return 1;
    }
    if (c == '\n') say(cnokeep ? PX_STR("[ASK] y or n\n") : PX_STR("[ASK] y, a, n or d\n"));
    return 1;
}

// --- The console ------------------------------------------------------------------

PX_COLD void consent_forget_uid(uint32_t uid) {
    cload();
    uint64_t fl = spin_lock_irqsave(&clock_);
    int k = 0;
    for (int i = 0; i < ccount; i++) if (ctab[i].uid != uid) ctab[k++] = ctab[i];
    int changed = k != ccount;
    ccount = k;
    spin_unlock_irqrestore(&clock_, fl);
    if (changed) csave();
}

PX_COLD void consent_cmd(const char* arg) {
    uint32_t who, alt;
    if (!users_asker(&who, &alt)) { terminal_puts(PX_STR("Locked: log in first.\n")); return; }
    int all = who == 0 || alt == 0;             // root sees everyone's
    while (*arg == ' ') arg++;
    int forget = arg[0] == 'f';
    while (*arg && *arg != ' ') arg++;
    while (*arg == ' ') arg++;
    int every = ceq(arg, PX_STR("all"));
    int num = 0;
    for (const char* p = arg; *p >= '0' && *p <= '9'; p++) num = num * 10 + (*p - '0');
    cload();
    uint64_t fl = spin_lock_irqsave(&clock_);
    int shown = 0, gone = 0, k = 0;
    for (int i = 0; i < ccount; i++) {
        crec_t* r = &ctab[i];
        int mine = all || r->uid == who;
        if (mine) shown++;
        if (forget && mine && (every || shown == num)) { gone++; continue; }
        ctab[k++] = *r;
        if (forget || !mine) continue;
        char nb[12];
        int n = 11;
        nb[n] = 0;
        uint32_t v = (uint32_t)shown;
        do { nb[--n] = (char)('0' + v % 10); v /= 10; } while (v && n);
        terminal_puts(nb + n);
        terminal_puts(PX_STR(". "));
        terminal_puts(r->id);
        terminal_puts(r->dec == 1 ? PX_STR("  always: ") : PX_STR("  never: "));
        terminal_puts(r->kind == ASK_NET ? PX_STR("network")
                    : r->kind == ASK_DIR ? PX_STR("folder ")
                    : r->arg == DEV_KEYS ? PX_STR("keys") : PX_STR("mouse"));
        if (r->kind == ASK_DIR) {
            terminal_puts(r->path[0] ? r->path : PX_STR("/"));
            terminal_puts(r->arg & H_WRITE ? PX_STR(" (read, change)") : PX_STR(" (read)"));
        }
        if (all) {
            terminal_puts(PX_STR("  uid "));
            nb[11] = 0; n = 11; v = r->uid;
            do { nb[--n] = (char)('0' + v % 10); v /= 10; } while (v && n);
            terminal_puts(nb + n);
        }
        terminal_putc('\n');
    }
    ccount = k;
    spin_unlock_irqrestore(&clock_, fl);
    if (forget) {
        if (gone && !csave()) { terminal_puts(PX_STR("Could not save the change.\n")); return; }
        terminal_puts(gone ? PX_STR("Forgotten: those apps will ask again.\n") : PX_STR("Nothing like that kept.\n"));
        write_serial(PX_STR("[ASK] decisions forgotten: "));
        char nb[12];
        int n = 11;
        nb[n] = 0;
        uint32_t v = (uint32_t)gone;
        do { nb[--n] = (char)('0' + v % 10); v /= 10; } while (v && n);
        write_serial(nb + n);
        write_serial(PX_STR("\n"));
        return;
    }
    write_serial(PX_STR("[ASK] kept decisions listed: "));
    {
        char nb[12];
        int n = 11;
        nb[n] = 0;
        uint32_t v = (uint32_t)shown;
        do { nb[--n] = (char)('0' + v % 10); v /= 10; } while (v && n);
        write_serial(nb + n);
        write_serial(PX_STR("\n"));
    }
    if (!shown) terminal_puts(PX_STR("No kept decisions: apps ask when they need something.\n"));
    else terminal_puts(PX_STR("consent forget N, or consent forget all\n"));
}
