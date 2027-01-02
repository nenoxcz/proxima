// Window Hop (stage 73): programs' windows on the desktop (abi/pxwnd.h).
//
// Each window's picture is memory the kernel owns: 2 MB pieces, mapped as
// large pages into the program that made the window and into the desktop
// when it asks (DESK_WMAP), so a frame is never copied between them. The
// mappings sit above every program's own memory window (uvm.c refuses to
// unmap or protect them there), each in its own 1 GB slot, and carry
// PTE_SHARED, so freeing a program's page tables never frees them. The
// pieces go back when the last mapping goes: the program's own one when the
// window goes or the program ends, the desktop's when it lets go (it always
// does after a change) or ends.
//
// Events for the program (keys, the pointer, the close button) come from
// the desktop (DESK_WEVENT) and wait in a queue per window. The keyboard's
// raw scan codes (key down and up, which games need) are kept for the
// desktop while it asks for them.
//
// Page tables are edited, and other cores told to flush, with no spinlock
// of ours held (a core waiting for our lock with interrupts off could not
// answer the flush).
#include <stdint.h>
#include <stddef.h>
#include "px_cold.h"
#include "kstring.h"
#include "serial.h"
#include "spinlock.h"
#include "sched.h"
#include "smp.h"
#include "mm.h"
#include "uvm.h"
#include "harden.h"
#include "syscall.h"
#include "fb.h"
#include "desk.h"
#include "pxdesk.h"
#include "pxwnd.h"

#define WND_N      32
#define WND_PER    8                    // windows one program may have
#define EVQ        256
#define SHM_BASE   0x20000000000ULL     // 2 TB
#define SHM_SLOT   (1ULL << 30)
#define SHM_SLOTS  96
#define PIECE      (2ULL << 20)
#define PHYS_MASK  0x000FFFFFFFFFF000ULL

typedef struct shm { uint32_t refs, n; uint64_t phys[]; } shm_t;

typedef struct {
    process_t* g;               // the leader it is mapped in, NULL: free
    shm_t* s;
    int busy;                   // being mapped or unmapped right now
} smap_t;

typedef struct {
    uint32_t gen;
    int pid;                    // the owner (leader's id), 0: free
    int mslot;                  // the owner's mapping (smap index), -1 none
    shm_t* s;
    px_wnd_info_t in;
    uint32_t shown;             // frames the desktop has shown
    uint32_t qh, qt;
    process_t* waiter;          // a thread of the owner waiting for events
    px_wnd_ev_t q[EVQ];
} wnd_t;

typedef struct {
    wnd_t w[WND_N];
    smap_t m[SHM_SLOTS];
    uint8_t raw[256];
} wnd_mem_t;

PX_BSS_LATE14 static wnd_mem_t* WM;
PX_BSS_LATE14 static volatile uint32_t wl;

// The lock, taken with interrupts off (the keyboard's interrupt takes it
// too). Our own, in the cold code: the spinlock.h one would put a copy of
// its slow path among the kernel's hot code, moving everything after it.
PX_LATE5 static uint64_t wl_lock(void) {
    uint64_t f = irq_save();
    while (__atomic_exchange_n(&wl, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&wl, __ATOMIC_RELAXED)) __asm__ volatile("pause");
    return f;
}
PX_LATE5 static void wl_unlock(uint64_t f) {
    __atomic_store_n(&wl, 0, __ATOMIC_RELEASE);
    irq_restore(f);
}
PX_BSS_LATE14 static volatile uint32_t wnd_serial, wnd_listed;
PX_BSS_LATE14 static process_t* desk_waiter;
PX_BSS_LATE14 static volatile int raw_on;
PX_BSS_LATE14 static int raw_pid, wait_pid;
PX_BSS_LATE14 static uint32_t raw_h, raw_t;
PX_BSS_LATE14 static int ptr_x, ptr_y;

PX_LATE5 static long cin(void* d, uint64_t s, uint64_t n) {
    if (!user_range_ok(s, n, 0)) return -PX_EINVAL;
    memcpy(d, (const void*)s, n);
    return 0;
}
PX_LATE5 static long cout(uint64_t d, const void* s, uint64_t n) {
    if (!user_range_ok(d, n, 1)) return -PX_EINVAL;
    memcpy((void*)d, s, n);
    return 0;
}

PX_LATE5 static int mem_ready(void) {
    if (WM) return 1;
    wnd_mem_t* m = (wnd_mem_t*)kmalloc(sizeof *m);
    if (!m) return 0;
    memset(m, 0, sizeof *m);
    uint64_t fl = wl_lock();
    if (!WM) { WM = m; m = NULL; }
    wl_unlock(fl);
    if (m) kfree(m);
    return 1;
}

// --- The pictures' memory ------------------------------------------------------

PX_LATE5 static shm_t* shm_new(uint64_t bytes) {
    uint32_t n = (uint32_t)((bytes + PIECE - 1) / PIECE);
    if (!n || n > SHM_SLOT / PIECE) return NULL;
    shm_t* s = (shm_t*)kmalloc(sizeof *s + n * sizeof(uint64_t));
    if (!s) return NULL;
    s->refs = 0;
    s->n = n;
    for (uint32_t i = 0; i < n; i++) {
        void* p = pmm_alloc_2m_zeroed();
        if (!p) {
            while (i--) pmm_free_2m_late((void*)s->phys[i]);
            kfree(s);
            return NULL;
        }
        s->phys[i] = (uint64_t)p;
    }
    return s;
}

// wl held: one reference less; the pieces go with the last
PX_LATE5 static shm_t* shm_drop_locked(shm_t* s) {
    if (s && --s->refs == 0) return s;      // the caller frees it outside the lock
    return NULL;
}
PX_LATE5 static void shm_free(shm_t* s) {
    if (!s) return;
    for (uint32_t i = 0; i < s->n; i++) pmm_free_2m_late((void*)s->phys[i]);
    kfree(s);
}

PX_LATE5 static uint64_t* pd_slot(process_t* g, uint64_t va) {
    uint64_t* pml4 = (uint64_t*)(g->cr3 + HHDM_OFFSET);
    uint64_t* pdpt = vmm_get_next_level(pml4, (va >> 39) & 0x1FF, 1);
    if (!pdpt || (pdpt[(va >> 30) & 0x1FF] & PTE_HUGE)) return NULL;
    uint64_t* pd = vmm_get_next_level(pdpt, (va >> 30) & 0x1FF, 1);
    return pd ? &pd[(va >> 21) & 0x1FF] : NULL;
}

// Map s into g (a new reference): the smap index, or -error
PX_LATE5 static long map_into(process_t* g, shm_t* s) {
    int i;
    uint64_t fl = wl_lock();
    for (i = 0; i < SHM_SLOTS; i++) if (!WM->m[i].g && !WM->m[i].busy) break;
    if (i == SHM_SLOTS) { wl_unlock(fl); return -PX_ENOMEM; }
    WM->m[i].busy = 1;
    s->refs++;
    wl_unlock(fl);

    uint64_t va = SHM_BASE + (uint64_t)i * SHM_SLOT;
    int had = uvm_lock_mine(g);
    if (!had) uvm_lock(g);
    uint32_t k;
    int bad = 0;
    for (k = 0; k < s->n; k++) {
        uint64_t* pde = pd_slot(g, va + k * PIECE);
        if (!pde || *pde) { bad = 1; break; }
        *pde = s->phys[k] | PTE_PRESENT | PTE_WRITE | PTE_USER | PTE_HUGE | PTE_SHARED | pte_nx;
    }
    if (bad) {
        for (uint32_t j = 0; j < k; j++) { uint64_t* pde = pd_slot(g, va + j * PIECE); if (pde) *pde = 0; }
        if (k) smp_tlb_shootdown(g->cr3);
    }
    if (!had) uvm_unlock(g);

    shm_t* gone = NULL;
    fl = wl_lock();
    WM->m[i].busy = 0;
    if (bad) gone = shm_drop_locked(s);
    else { WM->m[i].g = g; WM->m[i].s = s; }
    wl_unlock(fl);
    shm_free(gone);
    return bad ? -PX_ENOMEM : i;
}

PX_LATE5 static uint64_t slot_va(int i) { return SHM_BASE + (uint64_t)i * SHM_SLOT; }

// Take mapping i out of g (which must be the calling program: its page
// tables are edited) and drop its reference
PX_LATE5 static void unmap_slot(process_t* g, int i) {
    uint64_t fl = wl_lock();
    if (i < 0 || i >= SHM_SLOTS || WM->m[i].g != g || WM->m[i].busy) { wl_unlock(fl); return; }
    shm_t* s = WM->m[i].s;
    WM->m[i].busy = 1;
    wl_unlock(fl);

    uint64_t va = slot_va(i);
    int had = uvm_lock_mine(g);
    if (!had) uvm_lock(g);
    for (uint32_t k = 0; k < s->n; k++) {
        uint64_t* pde = pd_slot(g, va + k * PIECE);
        if (pde && (*pde & PTE_SHARED)) *pde = 0;
    }
    smp_tlb_shootdown(g->cr3);
    if (!had) uvm_unlock(g);

    fl = wl_lock();
    WM->m[i].busy = 0;
    WM->m[i].g = NULL;
    WM->m[i].s = NULL;
    shm_t* gone = shm_drop_locked(s);
    wl_unlock(fl);
    shm_free(gone);
}

// --- Windows ----------------------------------------------------------------------

PX_LATE5 static void changed_locked(wnd_t* w) {
    w->in.change++;
    wnd_serial++;
}
PX_LATE5 static void poke_desktop(void) {
    process_t* p = __atomic_load_n(&desk_waiter, __ATOMIC_ACQUIRE);
    if (p) sched_wake_side(p);
}

PX_LATE5 static uint32_t wid(int slot, uint32_t gen) { return ((gen & 0x3FFFFFF) << 6) | (uint32_t)(slot + 1); }

// wl held: the caller's window id, or NULL
PX_LATE5 static wnd_t* own_locked(int pid, uint32_t id) {
    int slot = (int)(id & 63) - 1;
    if (slot < 0 || slot >= WND_N) return NULL;
    wnd_t* w = &WM->w[slot];
    if (w->pid <= 0 || w->in.id != id || (pid && w->pid != pid)) return NULL;
    return w;
}

PX_LATE5 static void clip_title(char* t) { t[63] = 0; for (int i = 0; t[i]; i++) if ((uint8_t)t[i] < 32) t[i] = ' '; }

PX_LATE5 static int fit(const px_wnd_new_t* n) {
    return n->w >= 1 && n->h >= 1 && n->w <= WND_MAX_W && n->h <= WND_MAX_H;
}

// New frames for w x h x nbuf, mapped into g: the smap index and the shm
PX_LATE5 static long frames_new(process_t* g, uint32_t w, uint32_t h, uint32_t nbuf, uint32_t* stride, shm_t** out) {
    uint32_t st = (w + 15) & ~15u;
    shm_t* s = shm_new((uint64_t)st * h * 4 * nbuf);
    if (!s) return -PX_ENOMEM;
    long m = map_into(g, s);
    if (m < 0) { shm_free(s); return m; }
    *stride = st;
    *out = s;
    return m;
}

PX_LATE5 static long w_create(process_t* g, uint64_t un) {
    px_wnd_new_t n;
    if (cin(&n, un, sizeof n)) return -PX_EINVAL;
    if (!n.nbuf) n.nbuf = 1;
    if (!fit(&n) || n.nbuf > WND_MAX_BUF) return -PX_EINVAL;
    clip_title(n.title);
    if (!mem_ready()) return -PX_ENOMEM;
    // a place first (so a full table costs no memory)
    uint64_t fl = wl_lock();
    int slot = -1, mine = 0;
    for (int i = 0; i < WND_N; i++) {
        if (WM->w[i].pid == g->id) mine++;
        if (!WM->w[i].pid && slot < 0) slot = i;
    }
    if (slot < 0 || mine >= WND_PER) { wl_unlock(fl); return -PX_EFULL; }
    wnd_t* w = &WM->w[slot];
    w->pid = -1;                    // taken, not ready
    wl_unlock(fl);

    uint32_t st;
    shm_t* s;
    long m = frames_new(g, n.w, n.h, n.nbuf, &st, &s);
    fl = wl_lock();
    if (m < 0) { w->pid = 0; wl_unlock(fl); return m; }
    w->gen++;
    w->s = s;
    w->mslot = (int)m;
    w->shown = 0;
    w->qh = w->qt = 0;
    w->waiter = NULL;
    memset(&w->in, 0, sizeof w->in);
    w->in.id = wid(slot, w->gen);
    w->in.pid = (uint32_t)g->id;
    w->in.w = n.w; w->in.h = n.h; w->in.stride = st; w->in.nbuf = n.nbuf;
    w->in.flags = n.flags & (WND_F_SHOWN | WND_F_POPUP | WND_F_NOSIZE | WND_F_AUDIO);
    w->in.x = n.x; w->in.y = n.y;
    memcpy(w->in.title, n.title, 64);
    memcpy(w->in.prog, g->name, sizeof g->name);
    w->pid = g->id;
    changed_locked(w);
    wl_unlock(fl);
    poke_desktop();

    n.va = slot_va((int)m);
    n.stride = st;
    n.id = w->in.id;
    if (cout(un, &n, sizeof n)) return -PX_EINVAL;
    return n.id;
}

PX_LATE5 static long w_set(process_t* g, uint32_t id, uint64_t un, uint32_t bits) {
    px_wnd_new_t n;
    if (!WM || cin(&n, un, sizeof n)) return -PX_EINVAL;
    clip_title(n.title);
    int newsize = 0, oldm = -1;
    uint32_t nbuf = 0;
    uint64_t fl = wl_lock();
    wnd_t* w = own_locked(g->id, id);
    if (!w) { wl_unlock(fl); return -PX_EBADF; }
    if (bits & WND_SET_TITLE) memcpy(w->in.title, n.title, 64);
    if (bits & WND_SET_SHOW) w->in.flags = (w->in.flags & ~WND_F_SHOWN) | (n.flags & WND_F_SHOWN);
    if (bits & WND_SET_POS) { w->in.x = n.x; w->in.y = n.y; }
    if ((bits & WND_SET_SIZE) && (n.w != w->in.w || n.h != w->in.h)) newsize = 1;
    nbuf = w->in.nbuf;
    changed_locked(w);
    wl_unlock(fl);
    if (newsize) {
        if (!fit(&n)) return -PX_EINVAL;
        uint32_t st;
        shm_t* s;
        long m = frames_new(g, n.w, n.h, nbuf, &st, &s);
        if (m < 0) return m;
        fl = wl_lock();
        w = own_locked(g->id, id);
        if (!w) { wl_unlock(fl); unmap_slot(g, (int)m); return -PX_EBADF; }
        oldm = w->mslot;
        w->mslot = (int)m;
        w->s = s;
        w->in.w = n.w; w->in.h = n.h; w->in.stride = st;
        w->in.dw = 0;
        changed_locked(w);
        wl_unlock(fl);
        unmap_slot(g, oldm);
        n.va = slot_va((int)m);
        n.stride = st;
    } else {
        fl = wl_lock();
        w = own_locked(g->id, id);
        if (w) { n.va = slot_va(w->mslot); n.stride = w->in.stride; n.w = w->in.w; n.h = w->in.h; }
        wl_unlock(fl);
    }
    poke_desktop();
    n.id = id;
    return cout(un, &n, sizeof n) ? -PX_EINVAL : 0;
}

PX_LATE5 static long w_present(process_t* g, uint32_t id, uint64_t up) {
    px_wnd_present_t p;
    if (!WM || cin(&p, up, sizeof p)) return -PX_EINVAL;
    uint64_t until = sched_now_ms() + 100;
    int desk = desk_owner() != 0;
    process_t* me = current_process;
    for (;;) {
        uint64_t fl = wl_lock();
        wnd_t* w = own_locked(g->id, id);
        if (!w || p.buf >= w->in.nbuf) {
            if (w && w->waiter == me) w->waiter = NULL;
            wl_unlock(fl);
            return -PX_EINVAL;
        }
        // two frames ahead of the screen: wait a little for the desktop
        int ahead = p.wait && desk && (w->in.flags & WND_F_SHOWN) && w->in.frame - w->shown >= 2 &&
                    sched_now_ms() < until && !me->killed;
        if (ahead) {
            w->waiter = me;
            me->wake_flag = 0;
            wl_unlock(fl);
            me->in_sys = 1;
            sched_wait_side(5);
            continue;
        }
        if (w->waiter == me) w->waiter = NULL;
        w->in.front = p.buf;
        w->in.frame++;
        int32_t x0 = p.x, y0 = p.y, x1 = p.x + p.w, y1 = p.y + p.h;
        if (!p.w || !p.h) { x0 = 0; y0 = 0; x1 = (int32_t)w->in.w; y1 = (int32_t)w->in.h; }
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (int32_t)w->in.w) x1 = (int32_t)w->in.w;
        if (y1 > (int32_t)w->in.h) y1 = (int32_t)w->in.h;
        if (x1 > x0 && y1 > y0) {
            if (!w->in.dw) { w->in.dx = x0; w->in.dy = y0; w->in.dw = x1 - x0; w->in.dh = y1 - y0; }
            else {
                int32_t a = w->in.dx < x0 ? w->in.dx : x0, b = w->in.dy < y0 ? w->in.dy : y0;
                int32_t c = w->in.dx + w->in.dw > x1 ? w->in.dx + w->in.dw : x1;
                int32_t d = w->in.dy + w->in.dh > y1 ? w->in.dy + w->in.dh : y1;
                w->in.dx = a; w->in.dy = b; w->in.dw = c - a; w->in.dh = d - b;
            }
        }
        wnd_serial++;
        uint32_t shown = w->shown;
        wl_unlock(fl);
        poke_desktop();
        return shown;
    }
}

PX_LATE5 static long w_events(process_t* g, uint32_t id, uint64_t ub) {
    px_wnd_evbuf_t b;
    px_wnd_ev_t tmp[32];
    if (cin(&b, ub, sizeof b)) return -PX_EINVAL;
    if (!b.room) return 0;
    if (b.room > 32) b.room = 32;
    if (!user_range_ok(b.buf, (uint64_t)b.room * sizeof tmp[0], 1)) return -PX_EINVAL;
    if (!WM) return 0;
    uint64_t until = b.timeout_ms == 0xFFFFFFFFu ? 0 : sched_now_ms() + b.timeout_ms;
    process_t* me = current_process;
    for (;;) {
        uint32_t n = 0;
        int any = 0;
        uint64_t fl = wl_lock();
        for (int i = 0; i < WND_N && n < b.room; i++) {
            wnd_t* w = &WM->w[i];
            if (w->pid != g->id || (id && w->in.id != id)) continue;
            any = 1;
            while (w->qt != w->qh && n < b.room) { tmp[n++] = w->q[w->qt % EVQ]; w->qt++; }
        }
        int wait = !n && any && b.timeout_ms && (!until || sched_now_ms() < until) && !me->killed;
        for (int i = 0; i < WND_N; i++) {
            wnd_t* w = &WM->w[i];
            if (w->pid != g->id || (id && w->in.id != id)) continue;
            if (wait) w->waiter = me;
            else if (w->waiter == me) w->waiter = NULL;
        }
        if (wait) me->wake_flag = 0;
        wl_unlock(fl);
        if (n) { memcpy((void*)b.buf, tmp, n * sizeof tmp[0]); return n; }
        if (!any && id) return -PX_EBADF;
        if (!wait) return me->killed ? -PX_EINTR : 0;
        me->in_sys = 1;
        sched_wait_side(10);
    }
}

// wl held: empty the window's place; the owner's mapping slot comes back
PX_LATE5 static int w_free_locked(wnd_t* w) {
    int m = w->mslot;
    w->pid = 0;
    w->mslot = -1;
    w->s = NULL;
    w->waiter = NULL;
    w->in.id = 0;
    wnd_serial++;
    return m;
}

PX_LATE5 static long w_destroy(process_t* g, uint32_t id) {
    if (!WM) return -PX_EBADF;
    uint64_t fl = wl_lock();
    wnd_t* w = own_locked(g->id, id);
    int m = w ? w_free_locked(w) : -2;
    wl_unlock(fl);
    if (m == -2) return -PX_EBADF;
    unmap_slot(g, m);
    poke_desktop();
    return 0;
}

PX_LATE5 static long w_screen(uint64_t uo) {
    px_wnd_screen_t s = {0};
    if (fb) { s.w = (uint32_t)fb->width; s.h = (uint32_t)fb->height; }
    s.px = ptr_x; s.py = ptr_y;
    s.desktop = desk_owner() ? 1 : 0;
    return cout(uo, &s, sizeof s) ? -PX_EINVAL : 0;
}

PX_LATE5 long sys_wnd(struct regs* r) {
    process_t* g = proc_group(current_process);
    uint32_t op = (uint32_t)r->rdi;
    // (the empty asm keeps the compiler from making a jump table: tables land in .rodata)
    if (op == WND_CREATE) return w_create(g, r->rsi);
    __asm__ volatile("" : "+r"(op));
    if (op == WND_SET) return w_set(g, (uint32_t)r->rsi, r->rdx, (uint32_t)r->r10);
    __asm__ volatile("" : "+r"(op));
    if (op == WND_PRESENT) return w_present(g, (uint32_t)r->rsi, r->rdx);
    __asm__ volatile("" : "+r"(op));
    if (op == WND_EVENTS) return w_events(g, (uint32_t)r->rsi, r->rdx);
    __asm__ volatile("" : "+r"(op));
    if (op == WND_DESTROY) return w_destroy(g, (uint32_t)r->rsi);
    __asm__ volatile("" : "+r"(op));
    if (op == WND_SCREEN) return w_screen(r->rsi);
    return -PX_EINVAL;
}

// --- The desktop's side (sys_desk, only the program with the screen) ----------------

// DESK_WAIT: DESK_W_WIN when something changed since the last DESK_WLIST;
// me is the thread about to wait (NULL: done waiting)
PX_LATE5 uint32_t wnd_pending(process_t* me) {
    if (me) wait_pid = proc_group(me)->id;
    __atomic_store_n(&desk_waiter, me, __ATOMIC_RELEASE);
    if (__atomic_load_n(&raw_h, __ATOMIC_ACQUIRE) != raw_t) return DESK_W_WIN;   // a key went up too
    return __atomic_load_n(&wnd_serial, __ATOMIC_ACQUIRE) != wnd_listed ? DESK_W_WIN : 0;
}

PX_LATE5 void wnd_raw_key(uint8_t sc) {
    if (!__atomic_load_n(&raw_on, __ATOMIC_ACQUIRE) || !WM) return;
    uint64_t fl = wl_lock();
    if (raw_h - raw_t >= sizeof WM->raw) raw_t++;           // the oldest goes
    WM->raw[raw_h++ % sizeof WM->raw] = sc;
    wl_unlock(fl);
}

PX_LATE5 static long d_list(px_desk_text_t* t) {
    px_wnd_info_t tmp[WND_N];
    uint32_t room = t->len / sizeof tmp[0], n = 0;
    if (room > WND_N) room = WND_N;
    if (!room || !user_range_ok(t->buf, (uint64_t)room * sizeof tmp[0], 1)) return -PX_EINVAL;
    if (!WM) return 0;
    uint64_t fl = wl_lock();
    wnd_listed = wnd_serial;
    for (int i = 0; i < WND_N && n < room; i++) {
        wnd_t* w = &WM->w[i];
        if (w->pid <= 0) continue;
        tmp[n++] = w->in;
        w->in.dw = w->in.dh = 0;
    }
    wl_unlock(fl);
    memcpy((void*)t->buf, tmp, n * sizeof tmp[0]);
    return n;
}

PX_LATE5 static long d_map(process_t* g, uint32_t id) {
    if (!WM) return -PX_EBADF;
    uint64_t fl = wl_lock();
    wnd_t* w = own_locked(0, id);
    shm_t* s = w ? w->s : NULL;
    if (s) s->refs++;                       // held while we map it
    wl_unlock(fl);
    if (!s) return -PX_EBADF;
    long m = map_into(g, s);
    fl = wl_lock();
    shm_t* gone = shm_drop_locked(s);
    wl_unlock(fl);
    shm_free(gone);
    return m < 0 ? m : (long)slot_va((int)m);
}

PX_LATE5 static long d_unmap(process_t* g, uint64_t va) {
    if (!WM || va < SHM_BASE || (va - SHM_BASE) % SHM_SLOT) return -PX_EINVAL;
    uint64_t i = (va - SHM_BASE) / SHM_SLOT;
    if (i >= SHM_SLOTS) return -PX_EINVAL;
    unmap_slot(g, (int)i);
    return 0;
}

// wl held: an event for w's program
PX_LATE5 static void push_locked(wnd_t* w, const px_wnd_ev_t* e) {
    if (w->qh - w->qt >= EVQ) {
        // full: a move or a frame may go, a key or a click waits no longer
        if (e->kind == WND_EV_MOUSE && !e->down) return;
        w->qt++;
    }
    px_wnd_ev_t* d = &w->q[w->qh++ % EVQ];
    *d = *e;
    d->id = w->in.id;
    d->time_ms = (uint32_t)sched_now_ms();
}

PX_LATE5 static long d_event(uint64_t ue) {
    px_wnd_ev_t e;
    if (!WM || cin(&e, ue, sizeof e)) return -PX_EINVAL;
    uint64_t fl = wl_lock();
    wnd_t* w = own_locked(0, e.id);
    process_t* p = NULL;
    if (w) { push_locked(w, &e); p = w->waiter; }
    wl_unlock(fl);
    if (!w) return -PX_EBADF;
    if (p) sched_wake_side(p);
    return 0;
}

PX_LATE5 static long d_shown(uint32_t id, uint32_t frame) {
    if (!WM) return -PX_EBADF;
    uint64_t fl = wl_lock();
    wnd_t* w = own_locked(0, id);
    process_t* p = NULL;
    if (w) { if ((int32_t)(frame - w->shown) > 0) w->shown = frame; p = w->waiter; }
    wl_unlock(fl);
    if (p) sched_wake_side(p);
    return w ? 0 : -PX_EBADF;
}

PX_LATE5 static long d_raw(process_t* g, px_desk_text_t* t) {
    uint8_t tmp[256];
    if (!t->len || !user_range_ok(t->buf, t->len, 1)) return -PX_EINVAL;
    if (!mem_ready()) return -PX_ENOMEM;
    raw_pid = g->id;
    __atomic_store_n(&raw_on, 1, __ATOMIC_RELEASE);
    uint32_t n = 0;
    uint64_t fl = wl_lock();
    while (raw_t != raw_h && n < t->len && n < sizeof tmp) {
        tmp[n++] = WM->raw[raw_t % sizeof WM->raw];
        WM->raw[raw_t % sizeof WM->raw] = 0;        // no password stays here
        raw_t++;
    }
    wl_unlock(fl);
    memcpy((void*)t->buf, tmp, n);
    memset(tmp, 0, sizeof tmp);
    return n;
}

PX_LATE5 long wnd_desk(process_t* g, uint32_t op, uint64_t ut) {
    px_desk_text_t t;
    if (cin(&t, ut, sizeof t)) return -PX_EINVAL;
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_WLIST) return d_list(&t);
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_WMAP) return d_map(g, (uint32_t)t.pos);
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_WUNMAP) return d_unmap(g, t.pos);
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_WEVENT) return d_event(t.buf);
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_WSHOWN) return d_shown((uint32_t)t.pos, t.len);
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_RAWKEY) return d_raw(g, &t);
    __asm__ volatile("" : "+r"(op));
    if (op == DESK_WPTR) { ptr_x = (int32_t)(uint32_t)t.pos; ptr_y = (int32_t)(uint32_t)(t.pos >> 32); return 0; }
    return -PX_EINVAL;
}

// A program's leader is reaped (handle_process_gone): its windows and its
// mappings go. Its page tables are not touched (they are being freed and
// skip PTE_SHARED pieces); pieces nobody maps any more are freed.
PX_LATE5 void wnd_process_gone(process_t* p) {
    if (!WM) return;
    shm_t* gone[SHM_SLOTS];
    int ng = 0, any = 0;
    uint64_t fl = wl_lock();
    for (int i = 0; i < WND_N; i++) {
        wnd_t* w = &WM->w[i];
        if (w->pid == p->id) { w_free_locked(w); any = 1; }
    }
    for (int i = 0; i < SHM_SLOTS; i++) {
        smap_t* m = &WM->m[i];
        if (m->g != p) continue;
        shm_t* s = shm_drop_locked(m->s);
        if (s) gone[ng++] = s;
        m->g = NULL;
        m->s = NULL;
    }
    if (wait_pid == p->id) { desk_waiter = NULL; wait_pid = 0; }
    if (raw_pid == p->id) {
        raw_pid = 0;
        raw_on = 0;
        raw_h = raw_t = 0;
        memset(WM->raw, 0, sizeof WM->raw);
    }
    wl_unlock(fl);
    for (int i = 0; i < ng; i++) shm_free(gone[i]);
    if (any) poke_desktop();
}
