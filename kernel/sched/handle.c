// handle.c - Key Hop (stage 42): handles and the objects behind them.
//
// Every process (its leader; threads share it) has a table of handles. A
// handle names a kernel object (a folder, another process, one end of a
// channel) and carries the rights the holder has on it. Programs only ever
// see handle values, and those mean nothing outside the process:
//
//  - a value is (slot | generation << 6) mixed with a random key the
//    process got when its table was made, so the same slot in two processes
//    has two unrelated values, and a value read from another process (or
//    guessed) finds nothing here;
//  - the generation changes every time a slot is reused, so a closed
//    handle's value never comes back to life;
//  - every object has a generation too: SYS_H_REVOKE moves it on, and every
//    handle to the object, in every process, stops working at once;
//  - a handle may have a deadline (SYS_H_RESTRICT with a ttl);
//  - rights only go down: SYS_H_RESTRICT keeps the and of old and new;
//  - handles go to another process only through a channel (moved: the
//    sender loses it) or at spawn (copied, rights narrowed), and only with
//    H_TRANSFER (and H_DUP for a copy).
//
// A process can also be started inside a folder (SPAWN_JAIL): every path it
// names is checked against that folder (user_path in syscall.c), it starts
// with its working folder there, and its file abilities follow the folder
// handle's rights. Handles it is given still reach outside (that is what
// they are for: a file picker hands over one folder, not the disk).
//
// None of this is on a hot path: everything here sits in the cold segment,
// and the only check on the way of ordinary calls is one pointer test in
// user_path for jailed processes.
#include <stdint.h>
#include <stddef.h>
#include "kstring.h"
#include "mm.h"
#include "sched.h"
#include "syscall.h"
#include "handle.h"
#include "fat32.h"
#include "fatname.h"
#include "uvm.h"
#include "random.h"
#include "spinlock.h"
#include "px_cold.h"
#include "../../abi/pxwin.h"
#include "kstack.h"
#include "serial.h"
#include "app.h"
#include "users.h"
#include "net.h"
#include "fcache.h"
#include "fb.h"
#include "consent.h"
#include "desk.h"
#include "ac97.h"
#include "../../abi/pxwnd.h"

#define PX_EPIPE 32
#define DEVQ 240                // bytes a device object queues (stage 49)

typedef struct kobj {
    uint32_t kind;
    uint32_t refs;              // handles, messages and gates holding it (h_lock)
    uint32_t gen;               // moved on by revoke
    union {
        struct { int len; char path[FS_PATH_MAX]; } dir;   // "/A/B" without the last '/', "" the root
        struct { int pid; int state; int code; } proc;    // 0 running, 1 exited, 2 killed; code: a Windows program's exit code (stage 72)
        struct { struct chan* c; int side; } chan;
        struct hrel* rel;                                 // KO_FD, KO_TCP: what it carries, NULL once taken
        struct { uint32_t bits; } cap;                    // KO_CAP: the abilities it lends
        struct { uint32_t kind, n; uint8_t q[DEVQ]; } dev; // KO_DEV: what came in, not read yet
    };
} kobj_t;

// What a KO_FD or KO_TCP handle carries, kept apart from the object: when the
// object goes (or is revoked) under h_lock, possibly with the process lock
// held, this moves to h_reap and is closed later outside every lock
// (h_reap_now). Its address is the connection's owner while it travels.
typedef struct hrel {
    struct hrel* next;
    uint32_t kind;
    file_t* f;                  // KO_FD
    long sock;                  // KO_TCP
} hrel_t;

typedef struct msg {
    struct msg* next;
    uint32_t len, nh;
    kobj_t* h[MSG_MAX_H];
    uint32_t rights[MSG_MAX_H];
    uint64_t deadline[MSG_MAX_H];
    uint8_t data[];
} msg_t;

#define CHAN_DEPTH 64
typedef struct chan {
    msg_t* head[2];             // head[s]: messages waiting for end s
    msg_t* tail[2];
    int count[2];
    int closed[2];
    process_t* waiter[2];       // a thread sleeping in recv on end s
} chan_t;

#define HT_MAX   64
#define HT_SHIFT 6
#define GEN_MASK 0x1FFFFFFu
typedef struct { kobj_t* o; uint32_t rights, ogen, gen; uint64_t deadline; } hent_t;
typedef struct htab { uint32_t key, nstart; hent_t e[HT_MAX]; } htab_t;

struct pgate { kobj_t* jail; uint32_t ogen, rights; uint32_t ask; };
#define PG_ASK_NET  1           // stage 55: entitled to the network, not asked yet this run

PX_BSS_LATE static spinlock_t h_lock;
PX_BSS_LATE2 static hrel_t* h_reap;      // carried things to close (h_lock)

// --- Objects ---------------------------------------------------------------

static void obj_put_locked(kobj_t* o);
static void focus_drop_locked(kobj_t* o);

PX_SIDE static void msg_free_locked(msg_t* m) {
    for (uint32_t i = 0; i < m->nh; i++) obj_put_locked(m->h[i]);
    kfree(m);
}

// Let go of what a KO_FD or KO_TCP object carries: it is closed by the next
// handle call outside the locks
PX_SIDE static void release_locked(kobj_t* o) {
    if ((o->kind == KO_FD || o->kind == KO_TCP) && o->rel) {
        o->rel->next = h_reap;
        h_reap = o->rel;
        o->rel = NULL;
    }
}

PX_SIDE static void obj_put_locked(kobj_t* o) {
    if (!o || --o->refs) return;
    release_locked(o);
    if (o->kind == KO_DEV) focus_drop_locked(o);
    if (o->kind == KO_CHAN) {
        chan_t* c = o->chan.c;
        int s = o->chan.side;
        c->closed[s] = 1;
        // what was waiting for this end can never be read
        msg_t* m = c->head[s];
        c->head[s] = c->tail[s] = NULL;
        c->count[s] = 0;
        while (m) { msg_t* n = m->next; msg_free_locked(m); m = n; }
        if (c->closed[1 - s]) kfree(c);
    }
    kfree(o);
}

PX_SIDE static kobj_t* obj_new(uint32_t kind) {
    kobj_t* o = (kobj_t*)kmalloc(sizeof(kobj_t));
    if (!o) return NULL;
    memset(o, 0, sizeof *o);
    o->kind = kind;
    o->refs = 1;
    o->gen = 1;
    return o;
}

// --- Handle tables -----------------------------------------------------------

PX_SIDE static uint32_t h_value(htab_t* t, int i) {
    return (((t->e[i].gen << HT_SHIFT) | (uint32_t)i) ^ t->key) & 0x7FFFFFFFu;
}

PX_SIDE static htab_t* table_new(void) {
    htab_t* t = (htab_t*)kmalloc(sizeof(htab_t));
    if (!t) return NULL;
    memset(t, 0, sizeof *t);
    t->key = (uint32_t)random_u64() & 0x7FFFFFFFu;
    for (int i = 0; i < HT_MAX; i++) t->e[i].gen = 1 + (uint32_t)(random_u64() & 0xFFFF);
    return t;
}

// g's table, made on first use (outside h_lock: kmalloc)
PX_SIDE static htab_t* table_of(process_t* g) {
    if (g->ht) return g->ht;
    htab_t* t = table_new();
    if (!t) return NULL;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    int mine = 0;
    if (!g->ht) { g->ht = t; t = NULL; mine = 1; }
    spin_unlock_irqrestore(&h_lock, fl);
    kfree(t);
    if (mine) kstack_set_owner(g->kernel_stack, g);   // the reaper lets them go
    return g->ht;
}

// Put o (a reference the caller gives away) in a free slot: its value, or
// -PX_EFULL (the reference is dropped then)
PX_SIDE static long slot_put_locked(htab_t* t, kobj_t* o, uint32_t rights, uint64_t deadline) {
    for (int i = 0; i < HT_MAX; i++) {
        hent_t* e = &t->e[i];
        if (e->o) continue;
        do e->gen = (e->gen + 1) & GEN_MASK; while (!e->gen || !h_value(t, i));
        e->o = o;
        e->rights = rights;
        e->ogen = o->gen;
        e->deadline = deadline;
        return h_value(t, i);
    }
    obj_put_locked(o);
    return -PX_EFULL;
}

PX_SIDE static int free_slots_locked(htab_t* t) {
    int n = 0;
    for (int i = 0; i < HT_MAX; i++) if (!t->e[i].o) n++;
    return n;
}

// The slot behind value v, if it still names a live, unrevoked, unexpired
// handle; *err says why not
PX_SIDE static hent_t* slot_get_locked(htab_t* t, long v, long* err) {
    *err = -PX_EBADF;
    if (!t || v <= 0 || v > 0x7FFFFFFF) return NULL;
    uint32_t x = ((uint32_t)v ^ t->key) & 0x7FFFFFFFu;
    int i = (int)(x & (HT_MAX - 1));
    hent_t* e = &t->e[i];
    if (!e->o || e->gen != (x >> HT_SHIFT)) return NULL;
    if (e->ogen != e->o->gen) return NULL;                  // revoked
    if (e->deadline && sched_now_ms() >= e->deadline) { *err = -PX_ETIMEDOUT; return NULL; }
    return e;
}

PX_SIDE static void slot_clear_locked(hent_t* e) {
    kobj_t* o = e->o;
    e->o = NULL;
    e->rights = 0;
    obj_put_locked(o);
}

// Look up v: the object (with a reference for the caller) if it has kind
// and every right in need
PX_SIDE static kobj_t* h_get(process_t* g, long v, uint32_t kind, uint32_t need, uint32_t* rights, long* err) {
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hent_t* e = slot_get_locked(g->ht, v, err);
    kobj_t* o = NULL;
    if (e) {
        if (kind && e->o->kind != kind) *err = -PX_EBADF;
        else if ((e->rights & need) != need) *err = -PX_EPERM;
        else { o = e->o; o->refs++; if (rights) *rights = e->rights; }
    }
    spin_unlock_irqrestore(&h_lock, fl);
    return o;
}

PX_SIDE static void obj_put(kobj_t* o) {
    uint64_t fl = spin_lock_irqsave(&h_lock);
    obj_put_locked(o);
    spin_unlock_irqrestore(&h_lock, fl);
}

PX_SIDE static long h_add(process_t* g, kobj_t* o, uint32_t rights, uint64_t deadline) {
    htab_t* t = table_of(g);
    if (!t) { obj_put(o); return -PX_ENOMEM; }
    uint64_t fl = spin_lock_irqsave(&h_lock);
    long v = slot_put_locked(t, o, rights, deadline);
    spin_unlock_irqrestore(&h_lock, fl);
    return v;
}

// --- Program memory ------------------------------------------------------------

PX_SIDE static long copy_in(void* dst, uint64_t src, uint64_t n) {
    if (!user_range_ok(src, n, 0)) return -PX_EINVAL;
    memcpy(dst, (const void*)src, n);
    return 0;
}

PX_SIDE static long copy_out(uint64_t dst, const void* src, uint64_t n) {
    if (!user_range_ok(dst, n, 1)) return -PX_EINVAL;
    memcpy((void*)dst, src, n);
    return 0;
}

// A NUL-terminated string, checked a page at a time
PX_SIDE static long copy_str(char* out, uint64_t up, long max) {
    long n = 0;
    while (n < max) {
        uint64_t a = up + (uint64_t)n;
        uint64_t room = 4096 - (a & 4095);
        if (room > (uint64_t)(max - n)) room = (uint64_t)(max - n);
        if (!user_range_ok(a, room, 0)) return -PX_EINVAL;
        const char* s = (const char*)a;
        for (uint64_t i = 0; i < room; i++, n++) {
            out[n] = s[i];
            if (!s[i]) return n;
        }
    }
    return -PX_ENAMETOOLONG;
}

// --- Folders and the jail ------------------------------------------------------

PX_SIDE static char up_ascii(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

// Is path (absolute, normalized) the folder pre (len plen) or inside it?
// FAT names ignore case, so this does too.
PX_SIDE static int under(const char* pre, int plen, const char* path) {
    for (int i = 0; i < plen; i++) if (up_ascii(path[i]) != up_ascii(pre[i])) return 0;
    return path[plen] == 0 || path[plen] == '/';
}

PX_SIDE int handle_jail_ok(struct pgate* pg, const char* path) {
    kobj_t* j = pg->jail;
    if (j->gen != pg->ogen) return 0;          // its folder handle was revoked: nothing
    return under(j->dir.path, j->dir.len, path);
}

// Absolute, normalized path from a program path (against its working folder),
// inside its jail if it has one
PX_SIDE static long full_path(process_t* g, uint64_t up, char* out) {
    char buf[FS_PATH_MAX];
    long n = copy_str(buf, up, sizeof buf);
    if (n < 0) return n;
    if (fs_path_join(g->cwd, buf, out, FS_PATH_MAX) < 0) return -PX_ENAMETOOLONG;
    if (g->pg && !handle_jail_ok(g->pg, out)) { g->denied++; return -PX_EPERM; }
    return 0;
}

PX_SIDE static long px_fs_err(int rc) {
    switch (rc) {
    case FSE_OK: return 0;
    case FSE_PERM: return -PX_EPERM;
    case FSE_NOENT: return -PX_ENOENT;
    case FSE_SPACE: return -PX_ENOSPC;
    case FSE_NAME: return -PX_EINVAL;
    case FSE_EXISTS: return -PX_EEXIST;
    case FSE_BUSY: return -PX_EBUSY;
    case FSE_ISDIR: return -PX_EISDIR;
    case FSE_NOTDIR: return -PX_ENOTDIR;
    case FSE_NOTEMPTY: return -PX_ENOTEMPTY;
    default: return -PX_EIO;
    }
}

// The rights a folder handle may have, given the process's abilities
PX_SIDE static uint32_t dir_rights_allowed(process_t* g) {
    uint32_t r = H_TRANSFER | H_DUP | H_REVOKE;
    if (g->caps & CAP_FS_READ) r |= H_READ;
    if (g->caps & CAP_FS_WRITE) r |= H_WRITE;
    if (g->caps & CAP_SPAWN) r |= H_EXEC;
    if (g->pg) r &= g->pg->rights | H_TRANSFER | H_DUP | H_REVOKE;
    return r;
}

PX_SIDE static long h_dir(process_t* g, uint64_t up, uint32_t rights) {
    char path[FS_PATH_MAX];
    long e = full_path(g, up, path);
    if (e) return e;
    rights &= H_READ | H_WRITE | H_EXEC | H_TRANSFER | H_DUP | H_REVOKE;
    if (rights & ~dir_rights_allowed(g)) { g->denied++; return -PX_EPERM; }
    if (path[1]) {
        fat32_info_t in;
        int rc = fat32_lookup(path, &in, 0);
        if (rc != FSE_OK) return px_fs_err(rc);
        if (!(in.attr & 0x10)) return -PX_ENOTDIR;
    }
    kobj_t* o = obj_new(KO_DIR);
    if (!o) return -PX_ENOMEM;
    int n = 0;
    while (path[n]) n++;
    if (n == 1) n = 0;                          // "/": the root
    memcpy(o->dir.path, path, (size_t)n);
    o->dir.path[n] = 0;
    o->dir.len = n;
    return h_add(g, o, rights, 0);
}

// Fill a free file slot like SYS_OPEN / SYS_CREATE do (uvm_lock held)
PX_SIDE static long open_slot(process_t* g, const char* path, int create, int append) {
    fat32_info_t in;
    int rc = fat32_lookup(path, &in, !create);
    char* wp = NULL;
    if (create) {
        if (rc == FSE_OK) {
            if (in.attr & 0x18) return -PX_EISDIR;
            if ((in.attr & (FAT_ATTR_RO | FAT_ATTR_SYS)) && !(g->caps & CAP_ADMIN)) { g->denied++; return -PX_EPERM; }
        } else if (rc != FSE_NOENT) {
            return px_fs_err(rc);
        }
        int plen = 0;
        while (path[plen]) plen++;
        wp = (char*)kmalloc((size_t)plen + 1);
        if (!wp) return -PX_ENOMEM;
        memcpy(wp, path, (size_t)plen + 1);
    } else {
        if (rc != FSE_OK) return px_fs_err(rc);
        if ((in.attr & FAT_ATTR_SYS) && !(g->caps & CAP_ADMIN)) { g->denied++; return -PX_EPERM; }
    }
    int fd = -1;
    for (int i = 0; i < MAX_FD; i++) if (!g->fds[i].is_open) { fd = i; break; }
    if (fd < 0) { kfree(wp); return -PX_EFULL; }
    file_t* f = &g->fds[fd];
    memset(f, 0, sizeof *f);
    f->is_open = 1;
    if (create) {
        f->writing = 1;
        f->append = append != 0;
        f->wpath = wp;
    } else {
        f->start_cluster = in.cluster;
        f->size = (in.attr & 0x10) ? 0 : in.size;
        f->gen = in.gen;
        f->is_dir = (in.attr & 0x10) != 0;
    }
    return fd;
}

// SYS_H_AT: one file call on a path inside a folder handle. The handle is
// the permission: the process's jail and file abilities are not asked, only
// the handle's rights (and CAP_ADMIN for protected files, as everywhere).
PX_SIDE static long px_h_at(process_t* g, long hv, uint64_t up, uint64_t oparg, uint64_t extra) {
    int op = (int)(oparg & 0xFF);
    uint64_t arg = oparg >> 8;
    uint32_t need = (op == HAT_OPEN || op == HAT_STAT) ? H_READ : H_WRITE;
    if (op < HAT_OPEN || op > HAT_RMDIR) return -PX_EINVAL;
    long err;
    kobj_t* o = h_get(g, hv, KO_DIR, need, NULL, &err);
    if (!o) { if (err == -PX_EPERM) g->denied++; return err; }
    char rel[FS_PATH_MAX], path[FS_PATH_MAX];
    long n = copy_str(rel, up, sizeof rel);
    long ret;
    if (n < 0) { ret = n; goto out; }
    if (rel[0] == '/' || rel[0] == '\\') { ret = -PX_EINVAL; goto out; }   // relative only
    if (fs_path_join(o->dir.len ? o->dir.path : "", rel, path, FS_PATH_MAX) < 0) { ret = -PX_ENAMETOOLONG; goto out; }
    if (!under(o->dir.path, o->dir.len, path)) { g->denied++; ret = -PX_EPERM; goto out; }   // ".." out of it
    uint32_t root = (g->caps & CAP_ADMIN) ? FSW_ROOT : 0;
    switch (op) {
    case HAT_OPEN:
    case HAT_CREATE:
        uvm_lock(g);
        ret = open_slot(g, path, op == HAT_CREATE, (int)arg);
        uvm_unlock(g);
        break;
    case HAT_STAT: {
        fat32_info_t in;
        int rc = fat32_lookup(path, &in, 0);
        if (rc != FSE_OK) { ret = px_fs_err(rc); break; }
        px_stat_t st = { (in.attr & 0x10) ? 0 : in.size, (in.attr & 0x10) ? 3u : 1u, in.attr };
        ret = copy_out(extra, &st, sizeof st);
        break;
    }
    case HAT_UNLINK: ret = px_fs_err(fat32_delete(path, root)); break;
    case HAT_MKDIR:  ret = px_fs_err(fat32_mkdir(path, 0)); break;
    default:         ret = px_fs_err(fat32_rmdir(path, root)); break;
    }
    if (ret == -PX_EPERM) g->denied++;
out:
    obj_put(o);
    return ret;
}

// --- Processes ----------------------------------------------------------------

// The leader p is gone (proc_lock held, interrupts off): its process object
// says how it ended, and everything it held is let go
PX_LATE5 static void handle_process_gone_body(process_t* p);
// Stage 73: the body moved (.pxl_text5: a program's windows go too); this
// stub keeps the old size
PX_SIDE void handle_process_gone(process_t* p) {
    PX_FILL(242);
    handle_process_gone_body(p);
}

// Stage 44: what c may do now that we know who it is (app.h). Its abilities
// are cut to its entitlements (an unsigned program keeps only reading and
// writing files, and since stage 72 starting programs beside it). Unless its parent already keeps it in a folder, or it is a
// system tool (APP_ENT_FS_ALL), it is kept in its own: /APPS/<id> (made on
// its first run), or /APPS/UNSIGNED, which it also starts in. Call before
// c runs.
PX_SIDE void app_finish(process_t* c) {
    appid_t* a = app_of(c);
    // stage 72: an unsigned program may also start programs, only ones in its
    // own folder (the jail below), and they are kept there with it
    c->caps &= a ? (a->ent & APP_ENT_CAPS) : (uint32_t)(CAP_FS_READ | CAP_FS_WRITE | CAP_SPAWN);
    // stage 55: an app (not a system tool) starts without the network until
    // the person says yes once (its first network call asks), or always
    uint32_t ask = 0;
    if (a && !(a->ent & APP_ENT_FS_ALL) && (c->caps & CAP_NET)) {
        int d = consent_lookup(c->uid, a, ASK_NET, NULL, 0);
        if (d <= 0) {
            c->caps &= ~(uint32_t)CAP_NET;
            if (!d) ask = PG_ASK_NET;
        }
    }
    c->caps_start = (uint8_t)c->caps;
    if (c->pg) { c->pg->ask = ask; return; }
    char home[FS_PATH_MAX];
    int rc;
    if (a && (a->ent & APP_ENT_FS_ALL)) {
        // a tool that may use the whole disk: a user's run is kept in the
        // user's home folder instead (stage 53); root's is not kept anywhere
        if (!users_home(c->uid, home, FS_PATH_MAX)) return;
        rc = FSE_EXISTS;
    } else {
        int hl = users_home(c->uid, home, FS_PATH_MAX - 8);
        if (hl) memcpy(home + hl, PX_STR("/APPS"), 6); else memcpy(home, PX_STR("/APPS"), 6);
        fat32_mkdir(home, 0);                    // there already: fine
        app_home_uid(a, c->uid, home);
        rc = fat32_mkdir(home, 0);
    }
    int len = 0;
    while (home[len]) len++;
    kobj_t* j = obj_new(KO_DIR);
    struct pgate* pg = (struct pgate*)kmalloc(sizeof *pg);
    if (!j || !pg || (rc != FSE_OK && rc != FSE_EXISTS)) {
        // no folder to keep it in: no files at all
        kfree(j);
        kfree(pg);
        c->caps &= ~(uint32_t)(CAP_FS_READ | CAP_FS_WRITE | CAP_SPAWN);
        c->caps_start = (uint8_t)c->caps;
        write_serial(PX_STR("[APP] no folder for it: it gets no files\n"));
        return;
    }
    j->dir.len = len;
    memcpy(j->dir.path, home, (size_t)len + 1);
    pg->jail = j;
    pg->ogen = j->gen;
    pg->rights = H_READ | H_WRITE | ((c->caps & CAP_SPAWN) ? H_EXEC : 0);
    pg->ask = ask;
    memcpy(c->cwd, home, (size_t)len + 1);
    c->pg = pg;
    write_serial(PX_STR("[APP] "));
    write_serial(a ? a->id : PX_STR("unsigned program"));
    write_serial(PX_STR(" kept in "));
    write_serial(home);
    write_serial(PX_STR("\n"));
}

PX_LATE5 static process_t* spawn_any(const char* path, const char* cwd, const px_spawn_t* o, uint64_t uopts);
PX_LATE5 static long h_spawn_body(process_t* g, uint64_t up, uint64_t uopts);
// Stage 72: the body moved (.pxl_text5, h_spawn_body, with Windows programs
// and their command lines); this stub keeps h_spawn's old size, so the cold
// code after it (the homes' code among it) stays where stage 71 had it
PX_SIDE static long h_spawn(process_t* g, uint64_t up, uint64_t uopts) {
    PX_FILL(1345);
    return h_spawn_body(g, up, uopts);
}

// Sleep a little while waiting on something another core changes. Returns
// 0 to look again, or an error when the time is up or the program is being
// stopped.
// clear: forget an old wake (callers that took no part in sched_wake's
// handshake), or sched_wait would return at once every time.
PX_SIDE static long wait_step(uint64_t until, int clear) {
    process_t* me = current_process;
    if (clear) __atomic_store_n(&me->wake_flag, 0, __ATOMIC_RELEASE);
    if (me->killed || proc_group(me)->killed) return -PX_EINTR;
    uint64_t now = sched_now_ms();
    if (until && now >= until) return -PX_ETIMEDOUT;
    uint64_t ms = until ? until - now : 10;
    if (ms > 10) ms = 10;
    me->in_sys = 1;
    sched_wait_side((uint32_t)ms);
    return 0;
}

PX_SIDE static long h_wait(process_t* g, long hv, uint64_t timeout) {
    long err;
    kobj_t* o = h_get(g, hv, KO_PROC, H_WAIT, NULL, &err);
    if (!o) return err;
    uint64_t until = timeout ? sched_now_ms() + timeout : 0;
    long ret;
    for (;;) {
        int st = __atomic_load_n(&o->proc.state, __ATOMIC_ACQUIRE);
        if (st) { ret = st - 1; break; }
        if ((ret = wait_step(until, 1)) != 0) break;
    }
    obj_put(o);
    return ret;
}

PX_SIDE static long h_kill(process_t* g, long hv) {
    long err;
    kobj_t* o = h_get(g, hv, KO_PROC, H_KILL, NULL, &err);
    if (!o) return err;
    int pid = o->proc.pid, alive = __atomic_load_n(&o->proc.state, __ATOMIC_ACQUIRE) == 0;
    obj_put(o);
    if (alive) sched_kill_side(pid);
    return 0;
}

// Stage 51: a handle to a program that is already running, by its number.
// Stopping other programs is what CAP_KILL means, so this needs it (its own
// or lent through a handle). Never a kernel task or a program with CAP_ADMIN,
// unless the caller has CAP_ADMIN itself. The handle can wait and stop.
struct proc_find { kobj_t* fresh; kobj_t* got; uint32_t mycaps; };

// The live leader p with the wanted number (proc_lock held, interrupts off)
PX_SIDE static int proc_attach(process_t* p, void* arg) {
    struct proc_find* a = (struct proc_find*)arg;
    if (p->group || p->state == TASK_DEAD || !p->cr3) return -PX_ENOENT;
    if ((p->caps & CAP_ADMIN) && !(a->mycaps & CAP_ADMIN)) return -PX_EPERM;
    spin_lock(&h_lock);
    kobj_t* o = p->pobj;
    if (!o) {                  // its first handle: the object lives with it
        o = a->fresh;
        a->fresh = NULL;
        o->proc.pid = p->id;
        o->refs++;             // one for the program, one for the handle
        p->pobj = o;
    } else {
        o->refs++;
    }
    a->got = o;
    spin_unlock(&h_lock);
    return 0;
}

PX_SIDE static long h_proc(process_t* g, long pid, uint32_t rights) {
    if (!(g->caps & CAP_KILL) && !px_gate_more(g, CAP_KILL)) return -PX_EPERM;
    if (pid <= 0) return -PX_EINVAL;
    struct proc_find a = { obj_new(KO_PROC), NULL, g->caps };
    if (!a.fresh) return -PX_ENOMEM;
    long r = sched_with_proc((int)pid, proc_attach, &a);
    if (a.fresh) obj_put(a.fresh);
    if (r) { if (r == -PX_EPERM) g->denied++; return r; }
    return h_add(g, a.got, rights & (H_WAIT | H_KILL | H_TRANSFER | H_DUP | H_REVOKE), 0);
}

// --- Channels -----------------------------------------------------------------

PX_SIDE static long chan_create(process_t* g, uint64_t uout) {
    if (!user_range_ok(uout, 8, 1)) return -PX_EINVAL;
    htab_t* t = table_of(g);
    chan_t* c = (chan_t*)kmalloc(sizeof(chan_t));
    kobj_t* a = obj_new(KO_CHAN);
    kobj_t* b = obj_new(KO_CHAN);
    if (!t || !c || !a || !b) { kfree(c); kfree(a); kfree(b); return -PX_ENOMEM; }
    memset(c, 0, sizeof *c);
    a->chan.c = b->chan.c = c;
    a->chan.side = 0;
    b->chan.side = 1;
    uint32_t r = H_READ | H_WRITE | H_TRANSFER | H_DUP;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    long va = -PX_EFULL, vb = -PX_EFULL;
    if (free_slots_locked(t) >= 2) {
        va = slot_put_locked(t, a, r, 0);
        vb = slot_put_locked(t, b, r, 0);
    } else {
        obj_put_locked(a);          // closing both ends frees the channel
        obj_put_locked(b);
    }
    spin_unlock_irqrestore(&h_lock, fl);
    if (va < 0) return va;
    int32_t out[2] = { (int32_t)va, (int32_t)vb };
    memcpy((void*)uout, out, sizeof out);
    return 0;
}

PX_SIDE static long chan_send(process_t* g, long hv, uint64_t umsg) {
    px_msg_t m;
    if (copy_in(&m, umsg, sizeof m)) return -PX_EINVAL;
    if (m.len > MSG_MAX_BYTES || m.nh > MSG_MAX_H) return -PX_EINVAL;
    int32_t hs[MSG_MAX_H];
    if (m.nh && copy_in(hs, m.handles, m.nh * sizeof(int32_t))) return -PX_EINVAL;
    msg_t* k = (msg_t*)kmalloc(sizeof(msg_t) + m.len);
    if (!k) return -PX_ENOMEM;
    memset(k, 0, sizeof *k);
    k->len = m.len;
    if (m.len && copy_in(k->data, m.buf, m.len)) { kfree(k); return -PX_EINVAL; }

    long ret = 0;
    process_t* wake = NULL;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hent_t* ch = slot_get_locked(g->ht, hv, &ret);
    hent_t* moved[MSG_MAX_H];
    if (ch) ret = 0;
    if (ch && ch->o->kind != KO_CHAN) { ch = NULL; ret = -PX_EBADF; }
    if (ch && !(ch->rights & H_WRITE)) { ch = NULL; ret = -PX_EPERM; }
    if (ch) {
        chan_t* c = ch->o->chan.c;
        int peer = 1 - ch->o->chan.side;
        if (c->closed[peer]) ret = -PX_EPIPE;
        else if (c->count[peer] >= CHAN_DEPTH) ret = -PX_EAGAIN;
        // every handle must be movable, and none twice or the channel itself
        for (uint32_t i = 0; !ret && i < m.nh; i++) {
            hent_t* s = slot_get_locked(g->ht, hs[i], &ret);
            if (!s) break;
            ret = 0;
            if (s == ch) { ret = -PX_EINVAL; break; }
            if (!(s->rights & H_TRANSFER)) { ret = -PX_EPERM; break; }
            for (uint32_t j = 0; j < i; j++) if (moved[j] == s) ret = -PX_EINVAL;
            moved[i] = s;
        }
        if (!ret) {
            for (uint32_t i = 0; i < m.nh; i++) {
                k->h[i] = moved[i]->o;              // the slot's reference moves into the message
                k->rights[i] = moved[i]->rights;
                k->deadline[i] = moved[i]->deadline;
                moved[i]->o = NULL;
                moved[i]->rights = 0;
            }
            k->nh = m.nh;
            if (c->tail[peer]) c->tail[peer]->next = k; else c->head[peer] = k;
            c->tail[peer] = k;
            c->count[peer]++;
            wake = c->waiter[peer];
            k = NULL;
        }
    }
    spin_unlock_irqrestore(&h_lock, fl);
    kfree(k);
    if (wake) sched_wake_side(wake);
    return ret ? ret : (long)m.len;
}

PX_SIDE static long chan_recv(process_t* g, long hv, uint64_t umsg, uint64_t timeout) {
    px_msg_t m;
    if (copy_in(&m, umsg, sizeof m)) return -PX_EINVAL;
    if (m.nh > MSG_MAX_H) m.nh = MSG_MAX_H;
    htab_t* t = table_of(g);
    if (!t) return -PX_ENOMEM;
    uint64_t until = timeout ? sched_now_ms() + timeout : 0;
    process_t* me = current_process;
    for (;;) {
        long ret = 0;
        msg_t* k = NULL;
        int32_t vals[MSG_MAX_H];
        uint64_t fl = spin_lock_irqsave(&h_lock);
        hent_t* ch = slot_get_locked(t, hv, &ret);
        if (ch && ch->o->kind != KO_CHAN) { ch = NULL; ret = -PX_EBADF; }
        if (ch && !(ch->rights & H_READ)) { ch = NULL; ret = -PX_EPERM; }
        if (ch) {
            chan_t* c = ch->o->chan.c;
            int s = ch->o->chan.side;
            k = c->head[s];
            if (k) {
                if (k->len > m.len || k->nh > m.nh) { ret = -PX_ERANGE; k = NULL; }
                else if (free_slots_locked(t) < (int)k->nh) { ret = -PX_EFULL; k = NULL; }
                else {
                    c->head[s] = k->next;
                    if (!c->head[s]) c->tail[s] = NULL;
                    c->count[s]--;
                    for (uint32_t i = 0; i < k->nh; i++) {
                        vals[i] = (int32_t)slot_put_locked(t, k->h[i], k->rights[i], k->deadline[i]);
                        k->h[i] = NULL;
                    }
                }
                if (c->waiter[s] == me) c->waiter[s] = NULL;
            } else if (c->closed[1 - s]) {
                ret = -PX_EPIPE;
            } else {
                c->waiter[s] = me;
                me->wake_flag = 0;
                ret = 1;                        // wait
            }
        }
        spin_unlock_irqrestore(&h_lock, fl);
        if (k) {
            long r2 = copy_out(m.buf, k->data, k->len);
            m.nh = k->nh;
            if (!r2 && k->nh) r2 = copy_out(m.handles, vals, k->nh * sizeof(int32_t));
            if (!r2) r2 = copy_out(umsg + offsetof(px_msg_t, nh), &m.nh, sizeof m.nh);
            long len = k->len;
            kfree(k);
            return r2 ? r2 : len;
        }
        if (ret != 1) return ret;
        if ((ret = wait_step(until, 0)) != 0) return ret;
    }
}

// --- Files and connections (stage 47, Pass Hop) -----------------------------
//
// Three ways to hand over what the disk or the network gave a process:
//  - a file handle (KO_FILE) names one file. Whoever holds it opens it with
//    SYS_H_FOPEN, to read with H_READ, to write with H_WRITE, without file
//    abilities or a jail that lets them reach it: the handle is the
//    permission (as for SYS_H_AT). A program that may not see the disk can
//    be handed the one document it should edit, and nothing else.
//  - an open file (KO_FD): SYS_H_FDMOVE takes an fd out of this process,
//    with its place in the file and, for a file being written, the bytes so
//    far; SYS_H_FDTAKE puts it in the taker's fd table, once.
//  - a TCP connection or listener (KO_TCP): SYS_H_TCPMOVE takes the socket
//    from this process, SYS_H_TCPTAKE gives it to the taker, once. A server
//    can accept and hand each connection to a worker that has no network
//    ability of its own (sending, receiving and closing need no CAP_NET:
//    only the owner of a socket can use it).
// Revoking a KO_FD or KO_TCP handle, or dropping it untaken, closes what it
// carries (bytes written to a file nobody took are not saved).

PX_SIDE static void file_drop(file_t* f) {
    kfree(f->data);
    fcache_put(f->fc);
    kfree(f->wbuf);
    kfree(f->wpath);
    kfree(f);
}

PX_SIDE static void h_reap_now(void) {
    if (!__atomic_load_n(&h_reap, __ATOMIC_ACQUIRE)) return;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hrel_t* r = h_reap;
    h_reap = NULL;
    spin_unlock_irqrestore(&h_lock, fl);
    while (r) {
        hrel_t* n = r->next;
        if (r->kind == KO_TCP) tcp_close_token(r->sock, r);
        else file_drop(r->f);
        kfree(r);
        r = n;
    }
}

// path := folder o's path joined with the relative path at up, if it stays inside
PX_SIDE static long rel_join(process_t* g, kobj_t* o, uint64_t up, char* path) {
    char rel[FS_PATH_MAX];
    long n = copy_str(rel, up, sizeof rel);
    if (n < 0) return n;
    if (rel[0] == '/' || rel[0] == '\\') return -PX_EINVAL;                // relative only
    if (fs_path_join(o->dir.len ? o->dir.path : "", rel, path, FS_PATH_MAX) < 0) return -PX_ENAMETOOLONG;
    if (!under(o->dir.path, o->dir.len, path)) { g->denied++; return -PX_EPERM; }   // ".." out of it
    return 0;
}

#define HF_RIGHTS (H_READ | H_WRITE | H_TRANSFER | H_DUP | H_REVOKE)

PX_SIDE static long h_file(process_t* g, long dirh, uint64_t up, uint32_t rights) {
    rights &= HF_RIGHTS;
    char path[FS_PATH_MAX];
    long e;
    if (dirh) {
        // inside a folder handle, with at most its rights
        kobj_t* d = h_get(g, dirh, KO_DIR, rights & (H_READ | H_WRITE), NULL, &e);
        if (!d) { if (e == -PX_EPERM) g->denied++; return e; }
        e = rel_join(g, d, up, path);
        obj_put(d);
    } else {
        // by the process's own reach
        uint32_t ok = H_TRANSFER | H_DUP | H_REVOKE;
        if (g->caps & CAP_FS_READ) ok |= H_READ;
        if (g->caps & CAP_FS_WRITE) ok |= H_WRITE;
        if (g->pg) ok &= g->pg->rights | H_TRANSFER | H_DUP | H_REVOKE;
        e = full_path(g, up, path);
        if (!e && (rights & ~ok)) { g->denied++; e = -PX_EPERM; }
    }
    if (e) return e;
    if (!path[1]) return -PX_EISDIR;            // "/"
    fat32_info_t in;
    int rc = fat32_lookup(path, &in, 0);
    if (rc == FSE_OK) {
        if (in.attr & 0x18) return -PX_EISDIR;
        if ((in.attr & FAT_ATTR_SYS) && !(g->caps & CAP_ADMIN)) { g->denied++; return -PX_EPERM; }
    } else if (rc != FSE_NOENT || !(rights & H_WRITE)) {
        return px_fs_err(rc);                   // a file to come needs H_WRITE
    }
    kobj_t* o = obj_new(KO_FILE);
    if (!o) return -PX_ENOMEM;
    int n = 0;
    while (path[n]) n++;
    memcpy(o->dir.path, path, (size_t)n + 1);
    o->dir.len = n;
    return h_add(g, o, rights, 0);
}

PX_SIDE static long h_fopen(process_t* g, long hv, uint64_t mode) {
    if (mode > HF_APPEND) return -PX_EINVAL;
    long e;
    kobj_t* o = h_get(g, hv, KO_FILE, mode == HF_READ ? H_READ : H_WRITE, NULL, &e);
    if (!o) { if (e == -PX_EPERM) g->denied++; return e; }
    uvm_lock(g);
    long fd = open_slot(g, o->dir.path, mode != HF_READ, mode == HF_APPEND);
    uvm_unlock(g);
    obj_put(o);
    return fd;
}

// Room for one more handle (so a move never loses what it moves)
PX_SIDE static int h_room(process_t* g) {
    htab_t* t = table_of(g);
    if (!t) return 0;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    int n = free_slots_locked(t);
    spin_unlock_irqrestore(&h_lock, fl);
    return n > 0;
}

PX_SIDE static long h_fdmove(process_t* g, long fd, uint32_t rights) {
    if (fd < 0 || fd >= MAX_FD) return -PX_EBADF;
    if (!h_room(g)) return -PX_EFULL;
    hrel_t* rel = (hrel_t*)kmalloc(sizeof *rel);
    file_t* f = (file_t*)kmalloc(sizeof *f);
    kobj_t* o = obj_new(KO_FD);
    if (!rel || !f || !o) { kfree(rel); kfree(f); kfree(o); return -PX_ENOMEM; }
    uvm_lock(g);
    int open = g->fds[fd].is_open;
    if (open) {
        *f = g->fds[fd];
        memset(&g->fds[fd], 0, sizeof g->fds[fd]);
    }
    uvm_unlock(g);
    if (!open) { kfree(rel); kfree(f); kfree(o); return -PX_EBADF; }
    rel->kind = KO_FD;
    rel->f = f;
    o->rel = rel;
    rights &= (f->writing ? H_WRITE : H_READ) | H_TRANSFER | H_DUP | H_REVOKE;
    return h_add(g, o, rights, 0);
}

PX_SIDE static long h_fdtake(process_t* g, long hv) {
    long e;
    uint32_t rights = 0;
    kobj_t* o = h_get(g, hv, KO_FD, 0, &rights, &e);
    if (!o) return e;
    long ret = -PX_EBADF;
    uvm_lock(g);
    int fd = -1;
    for (int i = 0; i < MAX_FD; i++) if (!g->fds[i].is_open) { fd = i; break; }
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hrel_t* rel = o->rel;
    if (!rel) ret = -PX_EBADF;                  // taken already, or revoked
    else if (!(rights & (rel->f->writing ? H_WRITE : H_READ))) { ret = -PX_EPERM; rel = NULL; }
    else if (fd < 0) { ret = -PX_EFULL; rel = NULL; }
    else { o->rel = NULL; ret = fd; }
    spin_unlock_irqrestore(&h_lock, fl);
    if (rel) {
        g->fds[fd] = *rel->f;
        kfree(rel->f);
        kfree(rel);
    }
    uvm_unlock(g);
    if (ret == -PX_EPERM) g->denied++;
    obj_put(o);
    return ret;
}

PX_SIDE static long h_tcpmove(process_t* g, long sock, uint32_t rights) {
    if (!h_room(g)) return -PX_EFULL;
    hrel_t* rel = (hrel_t*)kmalloc(sizeof *rel);
    kobj_t* o = obj_new(KO_TCP);
    if (!rel || !o) { kfree(rel); kfree(o); return -PX_ENOMEM; }
    if (tcp_detach(sock, rel) < 0) { kfree(rel); kfree(o); return -PX_EBADF; }
    rel->kind = KO_TCP;
    rel->sock = sock;
    rel->f = NULL;
    o->rel = rel;
    return h_add(g, o, rights & HF_RIGHTS, 0);
}

PX_SIDE static long h_tcptake(process_t* g, long hv) {
    long e;
    kobj_t* o = h_get(g, hv, KO_TCP, H_READ | H_WRITE, NULL, &e);
    if (!o) { if (e == -PX_EPERM) g->denied++; return e; }
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hrel_t* rel = o->rel;
    o->rel = NULL;
    spin_unlock_irqrestore(&h_lock, fl);
    obj_put(o);
    if (!rel) return -PX_EBADF;                 // taken already, or revoked
    long s = tcp_attach(rel->sock, rel);
    kfree(rel);
    return s < 0 ? -PX_EPIPE : s;               // (the connection ended on the way)
}

// --- The calls -------------------------------------------------------------------

// Stage 43: random bytes for programs, from the kernel's ChaCha20 generator
// (random.c, seeded from RDSEED/RDRAND). getentropy() and the crypto
// library's keys and nonces come from here.
PX_SIDE static long get_random(uint64_t ubuf, uint64_t n) {
    uint8_t k[256];
    if (n > sizeof k) return -PX_EINVAL;
    if (!user_range_ok(ubuf, n, 1)) return -PX_EINVAL;
    random_bytes(k, n);
    memcpy((void*)ubuf, k, n);
    memset(k, 0, sizeof k);
    __asm__ volatile("" ::: "memory");
    return (long)n;
}

PX_SIDE static long h_restrict(process_t* g, long hv, uint32_t rights, uint64_t ttl) {
    htab_t* t = table_of(g);
    if (!t) return -PX_ENOMEM;
    long ret;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hent_t* s = slot_get_locked(t, hv, &ret);
    if (s && !(s->rights & H_DUP)) { s = NULL; ret = -PX_EPERM; }
    if (s) {
        uint64_t dl = s->deadline;
        if (ttl) {
            uint64_t d2 = sched_now_ms() + ttl;
            if (!dl || d2 < dl) dl = d2;
        }
        s->o->refs++;
        ret = slot_put_locked(t, s->o, s->rights & rights, dl);
    }
    spin_unlock_irqrestore(&h_lock, fl);
    return ret;
}

PX_SIDE static long h_close(process_t* g, long hv) {
    long ret;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hent_t* s = g->ht ? slot_get_locked(g->ht, hv, &ret) : NULL;
    if (!g->ht) ret = -PX_EBADF;
    if (!s && g->ht && ret == -PX_ETIMEDOUT) {       // expired: still closable
        uint32_t x = ((uint32_t)hv ^ g->ht->key) & 0x7FFFFFFFu;
        s = &g->ht->e[x & (HT_MAX - 1)];
    }
    if (s) { slot_clear_locked(s); ret = 0; }
    spin_unlock_irqrestore(&h_lock, fl);
    return ret;
}

PX_SIDE static long h_info(process_t* g, long hv, uint64_t uout) {
    long ret;
    px_hinfo_t in;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hent_t* s = slot_get_locked(g->ht, hv, &ret);
    if (s) {
        uint64_t now = sched_now_ms();
        in.kind = s->o->kind;
        in.rights = s->rights;
        in.ms_left = s->deadline ? s->deadline - now : ~0ULL;
        ret = 0;
    }
    spin_unlock_irqrestore(&h_lock, fl);
    return ret ? ret : copy_out(uout, &in, sizeof in);
}

PX_SIDE static long h_revoke(process_t* g, long hv) {
    long ret;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hent_t* s = slot_get_locked(g->ht, hv, &ret);
    if (s && !(s->rights & H_REVOKE)) { s = NULL; ret = -PX_EPERM; }
    if (s) {
        s->o->gen = (s->o->gen + 1) ? s->o->gen + 1 : 1;
        release_locked(s->o);       // a file or connection on its way is closed at once
        if (s->o->kind == KO_DEV) focus_drop_locked(s->o);   // and a device's focus ends
        ret = 0;
    }
    spin_unlock_irqrestore(&h_lock, fl);
    if (ret == -PX_EPERM) g->denied++;
    return ret;
}

PX_SIDE static long h_start(process_t* g, long i) {
    long ret = -PX_EBADF;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    htab_t* t = g->ht;
    if (t && i >= 0 && i < (long)t->nstart && t->e[i].o) ret = h_value(t, (int)i);
    spin_unlock_irqrestore(&h_lock, fl);
    return ret;
}

// --- Abilities and devices (stage 49, Dev Hop) -------------------------------
//
// Abilities as handles. A process may make a KO_CAP handle from abilities it
// has (CAP_LENDABLE: file reading and writing, the network) and pass it on,
// with a ttl if it likes. Whoever holds such a handle with H_READ may use
// those abilities as long as the handle lives: the abilities never go into
// its caps word. The gate's refusal path (px_gate_more) looks at the
// process's handles before it says no, so a revoke, a close or the deadline
// ends the lent ability at the next call, with nothing to undo, and a call
// that its own abilities allow never comes here. Two limits stay: an app
// never gets more than its entitlements (app_finish's ceiling, and the
// folder it is kept in for the file abilities), and an ability it gave up
// (SYS_DROPCAP) does not come back through a handle.
//
// Devices as handles. Programs have no way at all to read the keyboard or
// the pointer, or to look at the screen, except through a KO_DEV handle. The
// console makes them (`run +keys +mouse +screen prog`: the person at the
// machine says yes; SYS_H_DEV needs CAP_ADMIN, which only the console has)
// and they go to that one program, without H_TRANSFER: it can't hand them
// on. The keys and the pointer go to the program while it has the input
// focus (its first DIO_READ takes it, if nobody else has it); the console
// gets nothing then. F12 (Ctrl-] on a serial console) ends that handle for
// good and the keys come back to the console: a program can't keep them.
// The screen handle with H_READ copies out what the screen shows (a
// screenshot: the right an infostealer would want, so nothing else gives
// it). Camera and microphone have their kinds but no driver yet.

PX_BSS_LATE2 volatile uint32_t px_dev_focus;   // 1 keys, 2 pointer: someone has the focus
PX_BSS_LATE2 static kobj_t* focus_keys;        // h_lock; cleared when the object goes
PX_BSS_LATE2 static kobj_t* focus_ptr;
// Only a desktop owning both focused handles may opt into ordered reads.
// Do not change the device streams seen by ordinary programs.
PX_BSS_LATE2 static int ordered_input;
PX_BSS_LATE2 static uint8_t before_move[DEVQ/sizeof(px_ptr_ev_t)];

#define PTR_EV sizeof(px_ptr_ev_t)

// The abilities g may not get from a handle: past its entitlements (and its
// folder's rights for the file abilities), and what it dropped
PX_SIDE static uint32_t lend_ceiling(process_t* g) {
    appid_t* a = app_of(g);
    uint32_t c = a ? (a->ent & APP_ENT_CAPS) : (uint32_t)(CAP_FS_READ | CAP_FS_WRITE);
    if (g->pg) {
        if (!(g->pg->rights & H_READ)) c &= ~(uint32_t)CAP_FS_READ;
        if (!(g->pg->rights & H_WRITE)) c &= ~(uint32_t)CAP_FS_WRITE;
        if (!(g->pg->rights & H_EXEC)) c &= ~(uint32_t)CAP_SPAWN;
    }
    c &= ~(g->caps_start & ~g->caps);           // given up
    return c & CAP_LENDABLE;
}

// Stage 55: an app entitled to the network, not asked yet this run: ask the
// person now (once a run, whatever the answer)
PX_SIDE static int ask_net(process_t* g) {
    uint32_t was = __atomic_fetch_and(&g->pg->ask, ~(uint32_t)PG_ASK_NET, __ATOMIC_ACQ_REL);
    if (!(was & PG_ASK_NET)) return 0;          // another thread asked already
    if (!consent_ask(g, app_of(g), ASK_NET, NULL, 0)) return 0;
    __atomic_or_fetch(&g->caps, (uint32_t)CAP_NET, __ATOMIC_RELEASE);
    g->caps_start |= CAP_NET;
    return 1;
}

// The gate refused a call that needs `need`: do handles g holds lend the
// rest? Counts the refusal when they don't.
PX_SIDE int px_gate_more(process_t* g, uint32_t need) {
    uint32_t lent = 0;
    htab_t* t = g->ht;
    if (t && (need & ~g->caps & ~(uint32_t)CAP_LENDABLE) == 0) {
        uint64_t now = 0;
        uint64_t fl = spin_lock_irqsave(&h_lock);
        for (int i = 0; i < HT_MAX; i++) {
            hent_t* e = &t->e[i];
            if (!e->o || e->o->kind != KO_CAP || !(e->rights & H_READ) || e->ogen != e->o->gen) continue;
            if (e->deadline) {
                if (!now) now = sched_now_ms();
                if (now >= e->deadline) continue;
            }
            lent |= e->o->cap.bits;
        }
        spin_unlock_irqrestore(&h_lock, fl);
        lent &= lend_ceiling(g);
    }
    uint32_t miss = need & ~(g->caps | lent);
    if (!miss) return 1;
    if (miss == CAP_NET && g->pg && (g->pg->ask & PG_ASK_NET) && ask_net(g)) return 1;   // stage 55
    g->denied++;
    __atomic_add_fetch(&syscall_denied, 1, __ATOMIC_RELAXED);
    return 0;
}

PX_SIDE static long h_cap(process_t* g, uint32_t bits, uint32_t rights) {
    if (!bits || (bits & ~(uint32_t)CAP_LENDABLE)) return -PX_EINVAL;
    if (bits & ~g->caps) { g->denied++; return -PX_EPERM; }   // only what it has itself
    kobj_t* o = obj_new(KO_CAP);
    if (!o) return -PX_ENOMEM;
    o->cap.bits = bits;
    return h_add(g, o, rights & (H_READ | H_TRANSFER | H_DUP | H_REVOKE), 0);
}

PX_SIDE static kobj_t* dev_new(uint32_t kind) {
    if (kind == DEV_SCREEN && !fb) return NULL;   // headless: no screen to show
    if (kind != DEV_KEYS && kind != DEV_POINTER && kind != DEV_SCREEN) return NULL;
    kobj_t* o = obj_new(KO_DEV);
    if (o) o->dev.kind = kind;
    return o;
}

PX_SIDE static long h_dev(process_t* g, uint32_t kind, uint32_t rights) {
    if (!(g->caps & CAP_ADMIN)) { g->denied++; return -PX_EPERM; }
    if (kind == DEV_CAMERA || kind == DEV_MIC) return -PX_ENODEV;
    kobj_t* o = dev_new(kind);
    if (!o) return (kind >= DEV_KEYS && kind <= DEV_SCREEN) ? -PX_ENODEV : -PX_EINVAL;
    return h_add(g, o, rights & (H_READ | H_TRANSFER | H_DUP | H_REVOKE), 0);
}

// The object o no longer has the focus (h_lock)
PX_SIDE static void focus_drop_locked(kobj_t* o) {
    if (focus_keys==o || focus_ptr==o) ordered_input=0;
    if (focus_keys == o) { focus_keys = NULL; __atomic_and_fetch(&px_dev_focus, ~1u, __ATOMIC_RELEASE); }
    if (focus_ptr == o) { focus_ptr = NULL; __atomic_and_fetch(&px_dev_focus, ~2u, __ATOMIC_RELEASE); }
}

PX_SIDE static void devq_put_locked(kobj_t* o, const void* p, uint32_t n) {
    if (o->dev.n + n > DEVQ) return;            // full: dropped
    memcpy(o->dev.q + o->dev.n, p, n);
    o->dev.n += n;
}

PX_SIDE int handle_key_in(char c) {
    int took = 0;
    spin_lock(&h_lock);
    kobj_t* o = focus_keys;
    if (o) { devq_put_locked(o, &c, 1); took = 1; }
    spin_unlock(&h_lock);
    return took;
}

PX_SIDE int handle_desktop_key(uint8_t code) {
    spin_lock(&h_lock);
    int active=ordered_input && focus_keys;
    if (active && code && !consent_asking) devq_put_locked(focus_keys,&code,1);
    spin_unlock(&h_lock);
    return active;
}

PX_SIDE int handle_ptr_in(int dx, int dy, int buttons) {
    int took = 0;
    spin_lock(&h_lock);
    kobj_t* o = focus_ptr;
    if (o) {
        px_ptr_ev_t ev = { (int16_t)dx, (int16_t)dy, (uint16_t)buttons, 0 };
        if (ordered_input && o->dev.n+PTR_EV<=DEVQ)
            before_move[o->dev.n/PTR_EV]=(uint8_t)focus_keys->dev.n;
        devq_put_locked(o, &ev, PTR_EV);
        took = 1;
    }
    spin_unlock(&h_lock);
    return took;
}

// The keyboard and mouse interrupts hand every key and move here, out of
// line, so the interrupt handler that the timer and the disk also go
// through keeps its size
void terminal_on_char(char c);                      // gui/terminal.c
void console_input(char c);                         // gui/wm.c
void wm_handle_mouse(int rel_x, int rel_y, int left_button);   // gui/wm.c

PX_SIDE void handle_key_route(char c) {
    if (consent_asking && consent_key(c)) return;  // stage 55: a question is up
    if ((px_dev_focus & 1) && handle_key_in(c)) return;
    console_input(c);
    users_key(c);                                   // accounts first (stage 53)
}

PX_SIDE void handle_ptr_route(int dx, int dy, int buttons) {
    if ((px_dev_focus & 2) && handle_ptr_in(dx, dy, buttons)) return;
    wm_handle_mouse(dx, dy, buttons & 1);
}

// Secure attention key: whoever had the keys or the pointer loses that
// handle (every copy of it), and both come back to the console. Stage 68:
// the keyboard calls handle_attention_desk, which then hands the screen
// back from the desktop, or starts the desktop again from the console.
PX_SIDE void handle_attention(void) {
    int had = 0;
    spin_lock(&h_lock);
    kobj_t* k[2] = { focus_keys, focus_ptr };
    for (int i = 0; i < 2; i++) {
        if (!k[i] || (i && k[i] == k[0])) continue;
        k[i]->gen = (k[i]->gen + 1) ? k[i]->gen + 1 : 1;
        k[i]->dev.n = 0;
        focus_drop_locked(k[i]);
        had = 1;
    }
    spin_unlock(&h_lock);
    if (had) write_serial(PX_STR("[DEV] F12: keys and pointer back to the console\n"));
}
// Stage 68: F12 from the keyboard comes here (px_dev_focus: a program had
// the keys or the pointer)
PX_SIDE5 void handle_attention_desk(void) {
    int had = __atomic_load_n(&px_dev_focus, __ATOMIC_ACQUIRE) != 0;
    handle_attention();
    desk_attention(had);
}

PX_SIDE static long dev_capture(kobj_t* o, px_devio_t* d) {
    if (o->dev.kind != DEV_SCREEN) return -PX_EINVAL;
    if (!fb) return -PX_ENODEV;
    int32_t x = d->x, y = d->y, w = d->w, h = d->h;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || (uint32_t)x >= fb_w || (uint32_t)y >= fb_h) return -PX_EINVAL;
    if ((uint32_t)(x + w) > fb_w) w = (int32_t)fb_w - x;
    if ((uint32_t)(y + h) > fb_h) h = (int32_t)fb_h - y;
    uint64_t row = (uint64_t)w * 4;
    if ((uint64_t)d->len < row * (uint64_t)h || !user_range_ok(d->buf, row * (uint64_t)h, 1)) return -PX_EINVAL;
    const uint32_t* src = fb_shadow ? fb_shadow : (const uint32_t*)(uintptr_t)fb->address;
    for (int32_t r = 0; r < h; r++)
        memcpy((uint8_t*)d->buf + (uint64_t)r * row, src + (size_t)(y + r) * fb_stride + x, row);
    d->w = w;
    d->h = h;
    return (long)(row * (uint64_t)h);
}

PX_SIDE static long dev_read(kobj_t* o, px_devio_t* d, uint32_t gen) {
    if (o->dev.kind != DEV_KEYS && o->dev.kind != DEV_POINTER) return -PX_EINVAL;
    int keys = o->dev.kind == DEV_KEYS;
    uint32_t unit = keys ? 1 : (uint32_t)PTR_EV;
    if (d->len < unit || !user_range_ok(d->buf, d->len, 1)) return -PX_EINVAL;
    uint64_t until = d->timeout_ms ? sched_now_ms() + d->timeout_ms : 0;
    uint8_t tmp[DEVQ];
    for (int first = 1;; first = 0) {
        long ret = 0;
        uint32_t n = 0;
        uint64_t fl = spin_lock_irqsave(&h_lock);
        kobj_t** f = keys ? &focus_keys : &focus_ptr;
        if (o->gen != gen) ret = -PX_EBADF;          // F12 or revoke while it waited
        else if (*f && *f != o) ret = -PX_EBUSY;          // another program has it
        else {
            if (!*f) { *f = o; __atomic_or_fetch(&px_dev_focus, keys ? 1u : 2u, __ATOMIC_RELEASE); }
            n = o->dev.n;
            if (n > d->len) n = d->len;
            n -= n % unit;
            memcpy(tmp, o->dev.q, n);
            if (ordered_input && n) {
                uint32_t m=focus_ptr->dev.n/PTR_EV;
                if (keys) {
                    for(uint32_t i=0;i<m;i++) before_move[i]=before_move[i]>n?before_move[i]-n:0;
                } else {
                    for(uint32_t i=n/PTR_EV;i<m;i++) before_move[i-n/PTR_EV]=before_move[i];
                }
            }
            for (uint32_t i = n; i < o->dev.n; i++) o->dev.q[i - n] = o->dev.q[i];   // forward: safe
            o->dev.n -= n;
        }
        spin_unlock_irqrestore(&h_lock, fl);
        if (ret) return ret;
        if (n) { memcpy((void*)d->buf, tmp, n); return (long)n; }
        if ((ret = wait_step(until, first)) != 0) return ret;
    }
}

PX_SIDE static long px_h_devio(process_t* g, long hv, uint64_t ud) {
    px_devio_t d;
    if (copy_in(&d, ud, sizeof d)) return -PX_EINVAL;
    uint32_t need = d.op == DIO_INFO || d.op == DIO_RELEASE ? 0 : H_READ;
    long err;
    uint32_t gen = 0;
    kobj_t* o = NULL;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hent_t* e = slot_get_locked(g->ht, hv, &err);
    if (e && e->o->kind != KO_DEV) { e = NULL; err = -PX_EBADF; }
    if (e && (e->rights & need) != need) { e = NULL; err = -PX_EPERM; }
    if (e) { o = e->o; o->refs++; gen = o->gen; }
    spin_unlock_irqrestore(&h_lock, fl);
    if (!o) { if (err == -PX_EPERM) g->denied++; return err; }
    long ret;
    switch (d.op) {
    case DIO_INFO:
        d.kind = o->dev.kind;
        d.w = o->dev.kind == DEV_SCREEN ? (int32_t)fb_w : 0;
        d.h = o->dev.kind == DEV_SCREEN ? (int32_t)fb_h : 0;
        d.len = o->dev.n;
        ret = copy_out(ud, &d, sizeof d);
        break;
    case DIO_READ:
        ret = dev_read(o, &d, gen);            // ends if the handle is revoked meanwhile
        break;
    case DIO_CAPTURE:
        ret = dev_capture(o, &d);
        if (ret > 0 && copy_out(ud, &d, sizeof d)) ret = -PX_EINVAL;
        break;
    case DIO_RELEASE:
        fl = spin_lock_irqsave(&h_lock);
        focus_drop_locked(o);
        o->dev.n = 0;
        spin_unlock_irqrestore(&h_lock, fl);
        ret = 0;
        break;
    default:
        ret = -PX_EINVAL;
    }
    obj_put(o);
    return ret;
}

// The console's `run +keys +mouse +screen prog`: the devices named before a
// program go to that one program
PX_BSS_LATE2 static uint32_t shell_devs;       // bit per kind, for the next program

PX_SIDE static int same_word(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

PX_SIDE int handle_shell_word(const char* w) {
    uint32_t k = same_word(w, PX_STR("+keys")) ? DEV_KEYS
               : same_word(w, PX_STR("+mouse")) ? DEV_POINTER
               : same_word(w, PX_STR("+screen")) ? DEV_SCREEN : 0;
    if (k) { shell_devs |= 1u << k; return 1; }
    write_serial(PX_STR("[DEV] devices: +keys +mouse +screen\n"));
    return 0;
}

PX_SIDE void handle_shell_give(process_t* c) {
    uint32_t want = shell_devs;
    shell_devs = 0;
    if (!want) return;
    htab_t* t = table_new();
    if (!t) return;
    uint32_t n = 0;
    for (uint32_t k = DEV_KEYS; k <= DEV_SCREEN; k++) {
        if (!(want & (1u << k))) continue;
        kobj_t* o = dev_new(k);
        if (!o) continue;
        hent_t* s = &t->e[n];
        do s->gen = (s->gen + 1) & GEN_MASK; while (!s->gen || !h_value(t, (int)n));
        s->o = o;
        s->rights = H_READ | H_DUP;             // its own: no H_TRANSFER
        s->ogen = o->gen;
        n++;
    }
    t->nstart = n;
    c->ht = t;
    kstack_set_owner(c->kernel_stack, c);       // the reaper lets its handles go
    write_serial(PX_STR("[DEV] devices handed to the program as its start handles\n"));
}

// --- Stage 55 (Ask Hop): SYS_ASK -------------------------------------------------

// A folder an app may ask for: not the whole disk, not the system's own
// folders, not other apps' folders; a user's program only inside that
// user's home (and not its APPS folder), root's nowhere under /HOME
PX_SIDE static int ask_dir_ok(process_t* g, const char* path) {
    if (!path[1]) return 0;
    if (under(PX_STR("/SYSTEM"), 7, path) || under(PX_STR("/EFI"), 4, path) || under(PX_STR("/BOOT"), 5, path)
        || under(PX_STR("/APPS"), 5, path)) return 0;
    char home[FS_PATH_MAX];
    int hl = users_home(g->uid, home, FS_PATH_MAX - 8);
    if (!hl) return !under(PX_STR("/HOME"), 5, path);
    if (!under(home, hl, path)) return 0;
    memcpy(home + hl, PX_STR("/APPS"), 6);
    return !under(home, hl + 5, path);
}

PX_SIDE static long h_ask(process_t* g, uint32_t kind, uint64_t up, uint32_t arg) {
    appid_t* a = app_of(g);
    if (!a) { g->denied++; return -PX_EPERM; }  // an unsigned program asks for nothing
    if (kind == ASK_NET) {
        if (g->caps & CAP_NET) return 0;
        if (g->pg && (g->pg->ask & PG_ASK_NET) && ask_net(g)) return 0;
        g->denied++;
        return -PX_EPERM;
    }
    if (kind == ASK_DEV) {
        // APP_ENT_KEYS, _POINTER, _SCREEN follow DEV_KEYS, _POINTER, _SCREEN
        // (a shift, not a table: a table would land in .rodata)
        uint32_t ent = (arg >= DEV_KEYS && arg <= DEV_SCREEN) ? (uint32_t)APP_ENT_KEYS << (arg - DEV_KEYS) : 0;
        if (!ent) return (arg == DEV_CAMERA || arg == DEV_MIC) ? -PX_ENODEV : -PX_EINVAL;
        if (!(a->ent & ent)) { g->denied++; return -PX_EPERM; }
        if (arg == DEV_SCREEN && !fb) return -PX_ENODEV;
        if (!consent_ask(g, a, ASK_DEV, NULL, arg)) { g->denied++; return -PX_EPERM; }
        kobj_t* o = dev_new(arg);
        if (!o) return -PX_ENOMEM;
        return h_add(g, o, H_READ | H_DUP, 0);  // its own: no H_TRANSFER
    }
    if (kind != ASK_DIR) return -PX_EINVAL;
    uint32_t rights = arg & (H_READ | H_WRITE), ent = 0;
    if (!rights) return -PX_EINVAL;
    if (rights & H_READ) ent |= APP_ENT_FS_READ;
    if (rights & H_WRITE) ent |= APP_ENT_FS_WRITE;
    if ((a->ent & ent) != ent) { g->denied++; return -PX_EPERM; }
    char buf[FS_PATH_MAX], path[FS_PATH_MAX], up_path[FS_PATH_MAX];
    long n = copy_str(buf, up, sizeof buf);
    if (n < 0) return n;
    if (fs_path_join(g->cwd, buf, path, FS_PATH_MAX) < 0) return -PX_ENAMETOOLONG;
    if (!ask_dir_ok(g, path)) { g->denied++; return -PX_EPERM; }
    fat32_info_t in;
    int rc = fat32_lookup(path, &in, 0);
    if (rc != FSE_OK) return px_fs_err(rc);
    if (!(in.attr & 0x10)) return -PX_ENOTDIR;
    int len = 0;
    while (path[len]) { up_path[len] = up_ascii(path[len]); len++; }
    up_path[len] = 0;
    // a system tool that may use the whole disk already has it: no question
    if (g->pg && !consent_ask(g, a, ASK_DIR, up_path, rights)) { g->denied++; return -PX_EPERM; }
    kobj_t* o = obj_new(KO_DIR);
    if (!o) return -PX_ENOMEM;
    memcpy(o->dir.path, path, (size_t)len + 1);
    o->dir.len = len;
    return h_add(g, o, rights | H_DUP, 0);      // that folder only, and it can't hand it on
}

// (px_ names: their jump tables go to the cold segment with them, .rodata.px*)
PX_SIDE static long px_handle_call(uint64_t nr, struct regs* r) {
    process_t* me = current_process;
    if (!me || nr < SYS_H_BASE || nr >= SYS_H_END) return -1;
    process_t* g = proc_group(me);
    me->in_sys = 1;
    long a = (long)r->rdi;
    long ret;
    switch (nr) {
    case SYS_H_DIR:       ret = h_dir(g, r->rdi, (uint32_t)r->rsi); break;
    case SYS_H_RESTRICT:  ret = h_restrict(g, a, (uint32_t)r->rsi, r->rdx); break;
    case SYS_H_CLOSE:     ret = h_close(g, a); break;
    case SYS_H_INFO:      ret = h_info(g, a, r->rsi); break;
    case SYS_H_REVOKE:    ret = h_revoke(g, a); break;
    case SYS_H_AT:        ret = px_h_at(g, a, r->rsi, r->rdx, r->r10); break;
    case SYS_H_SPAWN:     ret = h_spawn(g, r->rdi, r->rsi); break;
    case SYS_H_START:     ret = h_start(g, a); break;
    case SYS_H_WAIT:      ret = h_wait(g, a, r->rsi); break;
    case SYS_H_KILL:      ret = h_kill(g, a); break;
    case SYS_CHAN_CREATE: ret = chan_create(g, r->rdi); break;
    case SYS_CHAN_SEND:   ret = chan_send(g, a, r->rsi); break;
    case SYS_GETRANDOM:   ret = get_random(r->rdi, r->rsi); break;
    case SYS_APP_INFO:    ret = app_sys_info(g, r->rdi); break;
    case SYS_APP_KEY:     ret = app_sys_key(g, r->rdi, r->rsi, r->rdx); break;
    case SYS_H_FILE:      ret = h_file(g, a, r->rsi, (uint32_t)r->rdx); break;
    case SYS_H_FOPEN:     ret = h_fopen(g, a, r->rsi); break;
    case SYS_H_FDMOVE:    ret = h_fdmove(g, a, (uint32_t)r->rsi); break;
    case SYS_H_FDTAKE:    ret = h_fdtake(g, a); break;
    case SYS_H_TCPMOVE:   ret = h_tcpmove(g, a, (uint32_t)r->rsi); break;
    case SYS_H_TCPTAKE:   ret = h_tcptake(g, a); break;
    case SYS_H_CAP:       ret = h_cap(g, (uint32_t)r->rdi, (uint32_t)r->rsi); break;
    case SYS_H_DEV:       ret = h_dev(g, (uint32_t)r->rdi, (uint32_t)r->rsi); break;
    case SYS_H_DEVIO:     ret = px_h_devio(g, a, r->rsi); break;
    case SYS_H_PROC:      ret = h_proc(g, a, (uint32_t)r->rsi); break;
    case SYS_ASK:         ret = h_ask(g, (uint32_t)r->rdi, r->rsi, (uint32_t)r->rdx); break;
    default:              ret = chan_recv(g, a, r->rsi, r->rdx); break;
    }
    h_reap_now();               // close what dropped or revoked handles carried
    me->in_sys = 0;
    return ret;
}

// A call number the main table doesn't have. Stage 66: the body moved
// (.pxl_text3) to take SYS_WIN too; this stub keeps sys_other's size
PX_LATE4 static void sys_other_late(struct regs* r);
PX_LATE5 static void sys_other_late5(struct regs* r);
PX_SIDE void sys_other(struct regs* r) {
    PX_FILL(18);
    sys_other_late5(r);
}
PX_LATE4 static void sys_other_late(struct regs* r) {
    if (r->rax == SYS_WIN) { r->rax = (uint64_t)sys_win(r); return; }
    r->rax = (uint64_t)px_handle_call(r->rax, r);
}

// --- Glass Hop (stage 68): the desktop ------------------------------------------


// The desktop's start handles: the keys, the pointer and the screen (as
// `run +keys +mouse +screen` gives them)
PX_LATE5 void handle_desk_give(process_t* c) {
    shell_devs = (1u << DEV_KEYS) | (1u << DEV_POINTER) | (1u << DEV_SCREEN);
    handle_shell_give(c);
}

// g holds hv, a screen handle it may read
PX_LATE5 static int desk_screen_ok(process_t* g, long hv) {
    long err;
    int ok = 0;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    hent_t* e = slot_get_locked(g->ht, hv, &err);
    if (e && e->o->kind == KO_DEV && e->o->dev.kind == DEV_SCREEN && (e->rights & H_READ) && e->ogen == e->o->gen) ok = 1;
    spin_unlock_irqrestore(&h_lock, fl);
    return ok;
}

// What waits for the desktop now: keys, pointer moves (DESK_W_*)
PX_LATE5 static uint32_t desk_pending(void) {
    uint32_t w = 0;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    if (focus_keys && focus_keys->dev.n) w |= DESK_W_KEYS;
    if (focus_ptr && focus_ptr->dev.n) w |= DESK_W_PTR;
    spin_unlock_irqrestore(&h_lock, fl);
    return w;
}

// Timestamps aren't needed. Each pointer event remembers how many keys
// had arrived when it was queued. Both queues are snapped under one lock.
PX_LATE5 static long desk_input(process_t* g,uint64_t ua) {
    px_desk_input_t p={0};
    _Static_assert(sizeof p.keys==DEVQ && sizeof p.moves==DEVQ && DEVQ<=255,"input queue size");
    if (!user_range_ok(ua,sizeof p,1) || copy_in(&p,ua,2*sizeof(int64_t))) return -PX_EINVAL;
    long err;
    uint64_t fl=spin_lock_irqsave(&h_lock);
    hent_t* k=slot_get_locked(g->ht,p.keyboard,&err);
    hent_t* m=slot_get_locked(g->ht,p.pointer,&err);
    if (!k || !m || k->o!=focus_keys || m->o!=focus_ptr ||
        !(k->rights & H_READ) || !(m->rights & H_READ) ||
        k->ogen!=k->o->gen || m->ogen!=m->o->gen) {
        spin_unlock_irqrestore(&h_lock,fl);
        return -PX_EBADF;
    }
    p.nkeys=focus_keys->dev.n;
    p.nmoves=focus_ptr->dev.n/PTR_EV;
    memcpy(p.keys,focus_keys->dev.q,p.nkeys);
    memcpy(p.moves,focus_ptr->dev.q,focus_ptr->dev.n);
    for(uint32_t i=0;i<p.nmoves;i++) p.moves[i].keys_before=ordered_input?before_move[i]:0;
    focus_keys->dev.n=focus_ptr->dev.n=0;
    ordered_input=1;
    spin_unlock_irqrestore(&h_lock,fl);
    return copy_out(ua,&p,sizeof p);
}

PX_LATE5 static long desk_present(uint64_t ua) {
    px_desk_rect_t q;
    if (copy_in(&q, ua, sizeof q)) return -PX_EINVAL;
    if (!fb || q.w <= 0 || q.h <= 0 || q.stride < fb_w) return -PX_EINVAL;
    int32_t x0 = q.x < 0 ? 0 : q.x, y0 = q.y < 0 ? 0 : q.y;
    int32_t x1 = q.x + q.w, y1 = q.y + q.h;
    if (x1 > (int32_t)fb_w) x1 = (int32_t)fb_w;
    if (y1 > (int32_t)fb_h) y1 = (int32_t)fb_h;
    if (x0 >= x1 || y0 >= y1) return 0;
    uint64_t first = q.buf + ((uint64_t)y0 * q.stride + (uint64_t)x0) * 4;
    uint64_t end = q.buf + ((uint64_t)(y1 - 1) * q.stride + (uint64_t)x1) * 4;
    if (end < first || !user_range_ok(first, end - first, 0)) return -PX_EINVAL;
    uint32_t* screen = (uint32_t*)fb->address;
    uint64_t row = (uint64_t)(x1 - x0) * 4;
    for (int32_t y = y0; y < y1; y++) {
        const uint32_t* src = (const uint32_t*)(q.buf + ((uint64_t)y * q.stride + (uint64_t)x0) * 4);
        size_t off = (size_t)y * fb_stride + (size_t)x0;
        memcpy(screen + off, src, row);
    }
    return 0;
}

// Copy the bounded stereo payload before acquiring the driver's IRQ lock.
PX_LATE5 static long desk_pcm_write(int pid, uint64_t ua) {
    px_desk_pcm_t q;
    uint32_t samples[DESK_PCM_MAX_FRAMES];
    if (copy_in(&q, ua, sizeof q) || q.reserved || !q.frames ||
        q.frames > DESK_PCM_MAX_FRAMES ||
        copy_in(samples, q.buf, (uint64_t)q.frames * sizeof(*samples))) return -PX_EINVAL;
    return ac97_pcm(pid, DESK_PCM_WRITE, samples, q.frames);
}

PX_LATE5 static long sys_desk(struct regs* r) {
    process_t* me = current_process;
    process_t* g = proc_group(me);
    uint32_t op = (uint32_t)r->rdi;
    if (!desk_screen_ok(g, (long)r->rsi)) { g->denied++; return -PX_EPERM; }
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_OWN) return desk_take(g->id);
    if (desk_owner() != g->id) return -PX_EPERM;      // the rest: only the program with the screen
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_PRESENT) return desk_present(r->rdx);
    if (op == DESK_INPUT) return desk_input(g,r->rdx);
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_INFO) {
        px_desk_info_t d;
        desk_info(&d);
        return copy_out(r->rdx, &d, sizeof d) ? -PX_EINVAL : 0;
    }
    if (op == DESK_NET) {
        net_info_t ni;
        net_info_late(&ni);
        px_desk_net_t route = { ni.gw, ni.dns, ni.mask };
        return copy_out(r->rdx, &route, sizeof route) ? -PX_EINVAL : 0;
    }
    if (op >= DESK_WLIST && op <= DESK_WPTR) return wnd_desk(g, op, r->rdx);
    if (op == DESK_PCM_WRITE) return desk_pcm_write(g->id, r->rdx);
    if (op == DESK_PCM_QUEUED || op == DESK_PCM_STOP) return ac97_pcm(g->id, op, NULL, 0);
    px_desk_text_t t;
    if (copy_in(&t, r->rdx, sizeof t)) return -PX_EINVAL;
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_TEXT) {             // at once: DESK_WAIT waits
        char tmp[512];
        if (!t.len || !user_range_ok(t.buf, t.len, 1)) return -PX_EINVAL;
        uint32_t n = desk_text_take(tmp, t.len < sizeof tmp ? t.len : sizeof tmp, &t.pos);
        memcpy((void*)t.buf, tmp, n);
        return copy_out(r->rdx, &t, sizeof t) ? -PX_EINVAL : (long)n;
    }
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_TYPE) {
        char tmp[512];
        if (t.len > sizeof tmp || copy_in(tmp, t.buf, t.len)) return -PX_EINVAL;
        long n = desk_type(tmp, t.len);
        memset(tmp, 0, sizeof tmp);
        return n;
    }
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_WAIT) {
        uint64_t until = sched_now_ms() + (t.timeout_ms ? t.timeout_ms : 1);
        for (int first = 1;; first = 0) {
            uint32_t w = desk_pending() | wnd_pending(me);
            if (desk_text_pos() > t.pos) w |= DESK_W_TEXT;
            if (w) { wnd_pending(NULL); return w; }
            long s = wait_step(until, first);
            if (s) wnd_pending(NULL);
            if (s == -PX_ETIMEDOUT) return 0;
            if (s) return s;
        }
    }
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_PROCS) {
        px_desk_proc_t* info = desk_procs_buf();
        if (!info) return -PX_ENOMEM;
        uint32_t room = t.len / sizeof info[0];
        if (room > 32) room = 32;
        if (!room || !user_range_ok(t.buf, (uint64_t)room * sizeof info[0], 1)) return -PX_EINVAL;
        int n = sched_desk_procs(info, (int)room);
        memcpy((void*)t.buf, info, (uint64_t)n * sizeof info[0]);
        return n;
    }
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_LINE) {
        char tmp[64];
        int n = terminal_cur_line(tmp, sizeof tmp);
        if (!t.len || !user_range_ok(t.buf, t.len, 1)) return -PX_EINVAL;
        if ((uint32_t)n >= t.len) n = (int)t.len - 1;
        memcpy((void*)t.buf, tmp, (uint64_t)n);
        ((char*)t.buf)[n] = 0;
        return n;
    }
    return -PX_EINVAL;
}

PX_LATE5 static void sys_other_late5(struct regs* r) {
    if (r->rax == SYS_DESK) { r->rax = (uint64_t)sys_desk(r); return; }
    if (r->rax == SYS_WND) { r->rax = (uint64_t)sys_wnd(r); return; }
    sys_other_late(r);
}

// --- Stage 72 (Pipe Hop): Windows programs started by a program ------------------------
// SYS_H_SPAWN starts a Windows .exe too, with the command line that follows
// the record when SPAWN_ARGS is set; an ELF program ignores it.
PX_LATE5 static process_t* spawn_any(const char* path, const char* cwd, const px_spawn_t* o, uint64_t uopts) {
    if (!pe_is_exe(path)) return spawn_elf_process(path, cwd);
    char args[512];
    args[0] = 0;
    if (o->flags & SPAWN_ARGS) {
        uint64_t ua;
        if (copy_in(&ua, uopts + offsetof(px_spawn_args_t, args), sizeof ua)) return NULL;
        if (ua) {
            int n = 0;
            for (; n < (int)sizeof args - 1; n++) {
                char ch;
                if (copy_in(&ch, ua + (uint64_t)n, 1)) return NULL;
                if (!ch) break;
                args[n] = ch;
            }
            args[n] = 0;
        }
    }
    return spawn_pe_args(path, cwd, args[0] ? args : NULL);
}

// A Windows program told the kernel its exit code (PXWIN_EXIT): the handle
// to it can read the code afterwards
PX_LATE5 void handle_win_code(process_t* g, uint32_t code) {
    uint64_t fl = spin_lock_irqsave(&h_lock);
    if (g->pobj) g->pobj->proc.code = (int)code;
    spin_unlock_irqrestore(&h_lock, fl);
}
PX_LATE5 long handle_win_code_of(process_t* g, long hv) {
    long err;
    kobj_t* o = h_get(g, hv, KO_PROC, H_WAIT, NULL, &err);
    if (!o) return err;
    int st = __atomic_load_n(&o->proc.state, __ATOMIC_ACQUIRE);
    long r = !st ? -PX_EAGAIN : st == 2 ? 1 : (long)(uint32_t)o->proc.code;
    obj_put(o);
    return r;
}

// --- Stage 72: h_spawn's body -----------------------------------------------------------
PX_LATE5 static long h_spawn_body(process_t* g, uint64_t up, uint64_t uopts) {
    // stage 51: a lent CAP_SPAWN starts programs too (px_gate_more counts a
    // refusal); the child gets only the parent's own abilities, never lent ones
    if (!(g->caps & CAP_SPAWN) && !px_gate_more(g, CAP_SPAWN)) return -PX_EPERM;
    px_spawn_t o;
    if (copy_in(&o, uopts, sizeof o)) return -PX_EINVAL;
    if (o.nh > SPAWN_MAX_H || ((o.flags & SPAWN_JAIL) && (o.jail < 0 || (uint32_t)o.jail >= o.nh))) return -PX_EINVAL;
    char path[FS_PATH_MAX];
    long e = full_path(g, up, path);
    if (e) return e;

    // What the child gets: references taken now, so a revoke or close in
    // between can't hand it something stale
    kobj_t* ho[SPAWN_MAX_H] = {0};
    uint32_t hr[SPAWN_MAX_H];
    uint64_t hd[SPAWN_MAX_H];
    long ret = 0;
    uint64_t fl = spin_lock_irqsave(&h_lock);
    for (uint32_t i = 0; i < o.nh; i++) {
        hent_t* s = slot_get_locked(g->ht, o.handles[i], &ret);
        if (!s) break;
        if ((s->rights & (H_TRANSFER | H_DUP)) != (H_TRANSFER | H_DUP)) { ret = -PX_EPERM; break; }
        ho[i] = s->o;
        s->o->refs++;
        hr[i] = s->rights & o.rights[i];
        hd[i] = s->deadline;
        ret = 0;
    }
    spin_unlock_irqrestore(&h_lock, fl);
    kobj_t* jail = NULL;
    uint32_t jrights = 0;
    if (!ret && (o.flags & SPAWN_JAIL)) {
        jail = ho[o.jail];
        jrights = hr[o.jail];
        if (jail->kind != KO_DIR || !(jrights & H_READ)) ret = -PX_EINVAL;
    }
    struct pgate* pg = NULL;
    htab_t* t = NULL;
    kobj_t* po = obj_new(KO_PROC);
    process_t* c = NULL;
    if (!ret) {
        t = table_new();
        if (jail || g->pg) pg = (struct pgate*)kmalloc(sizeof *pg);
        if (!po || !t || ((jail || g->pg) && !pg)) ret = -PX_ENOMEM;
    }
    if (!ret) {
        // Its working folder: the jail, else where the parent is
        char cwd[FS_PATH_MAX];
        const char* cw = g->cwd;
        if (jail) {
            memcpy(cwd, jail->dir.path, (size_t)jail->dir.len + 1);
            cw = cwd;
        }
        c = spawn_any(path, cw, &o, uopts);
        if (!c) ret = -PX_ENOENT;
    }
    if (ret) {
        fl = spin_lock_irqsave(&h_lock);
        for (uint32_t i = 0; i < o.nh; i++) obj_put_locked(ho[i]);
        obj_put_locked(po);
        spin_unlock_irqrestore(&h_lock, fl);
        kfree(t);
        kfree(pg);
        return ret;
    }

    c->uid = g->uid;
    c->caps = g->caps & o.caps;
    fl = spin_lock_irqsave(&h_lock);
    if (jail) {
        // file abilities follow the folder's rights
        uint32_t keep = ~(uint32_t)(CAP_FS_READ | CAP_FS_WRITE | CAP_SPAWN);
        if (jrights & H_READ) keep |= CAP_FS_READ;
        if (jrights & H_WRITE) keep |= CAP_FS_WRITE;
        if (jrights & H_EXEC) keep |= CAP_SPAWN;
        c->caps &= keep;
        pg->jail = jail;
        jail->refs++;
        pg->ogen = jail->gen;
        pg->rights = jrights;
        c->pg = pg;
    } else if (g->pg) {
        // a jailed parent's children stay in its jail
        *pg = *g->pg;
        pg->jail->refs++;
        c->pg = pg;
    }
    for (uint32_t i = 0; i < o.nh; i++) {
        hent_t* s = &t->e[i];
        do s->gen = (s->gen + 1) & GEN_MASK; while (!s->gen || !h_value(t, (int)i));
        s->o = ho[i];
        s->rights = hr[i];
        s->ogen = ho[i]->gen;
        s->deadline = hd[i];
    }
    t->nstart = o.nh;
    c->ht = t;
    po->proc.pid = c->id;
    po->refs++;                 // one for the child, one for the parent's handle
    c->pobj = po;
    spin_unlock_irqrestore(&h_lock, fl);
    app_finish(c);
    kstack_set_owner(c->kernel_stack, c);   // the reaper lets its handles go
    sched_add(c);
    return h_add(g, po, H_WAIT | H_KILL | H_TRANSFER | H_DUP, 0);
}

// --- Stage 73: handle_process_gone's body ---------------------------------------------------
PX_LATE5 static void handle_process_gone_body(process_t* p) {
    uint64_t fl = spin_lock_irqsave(&h_lock);
    if (p->pobj) { p->pobj->proc.state = p->killed ? 2 : 1; obj_put_locked(p->pobj); p->pobj = NULL; }
    if (p->ht) {
        for (int i = 0; i < HT_MAX; i++) if (p->ht->e[i].o) slot_clear_locked(&p->ht->e[i]);
    }
    struct pgate* pg = p->pg;
    if (pg) { obj_put_locked(pg->jail); p->pg = NULL; }
    spin_unlock_irqrestore(&h_lock, fl);
    kfree(p->ht);
    p->ht = NULL;
    kfree(pg);
    app_forget(p);
    wnd_process_gone(p);
}
