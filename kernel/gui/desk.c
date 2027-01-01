// Glass Hop (stage 68): the kernel's side of the desktop (user/desk,
// DESKTOP.ELF). The desktop is an ordinary signed program: the kernel hands
// it the keys, the pointer and the screen at start, stops drawing its own
// console screen while the desktop has the screen, keeps a copy of
// everything the console prints (the desktop's Terminal shows it), and runs
// keys the desktop types on core 0, where the console's own keys run.
// F12 (secure attention) still takes the keys back: the desktop ends and
// the console shows again; F12 at the console starts the desktop again.
// Everything here is new code after all older code (.pxl_text5).
#include <stdint.h>
#include <stddef.h>
#include "px_cold.h"
#include "kstring.h"
#include "serial.h"
#include "spinlock.h"
#include "sched.h"
#include "smp.h"
#include "lapic.h"
#include "fb.h"
#include "fat32.h"
#include "handle.h"
#include "users.h"
#include "net.h"
#include "consent.h"
#include "mm.h"
#include "desk.h"
#include "ac97.h"

#define TAP_SIZE (64 * 1024)          // the console's last 64 KB of text
#define INJ_SIZE 1024                 // keys typed by the desktop, not run yet

// The buffers come from the heap when the desktop first starts, so that
// .bss (and the cold code after it) keeps its size
typedef struct {
    char tap[TAP_SIZE];
    char inj[INJ_SIZE];
    px_desk_proc_t procs[32];
} desk_mem_t;
PX_BSS_LATE13 static desk_mem_t* dm;
#define tap_buf (dm->tap)
#define inj_buf (dm->inj)
PX_BSS_LATE13 static volatile uint64_t tap_head;
PX_BSS_LATE13 static spinlock_t tap_lock;
PX_BSS_LATE13 static uint32_t inj_head, inj_tail;
PX_BSS_LATE13 static spinlock_t inj_lock;
PX_BSS_LATE13 static volatile int desk_pid;       // the program that has the screen, 0: none
PX_BSS_LATE13 static int desk_tries;              // autostart: done once at boot
PX_BSS_LATE13 static volatile int desk_again;     // F12 at the console: start it again

// Every line the console finishes (term_newline: a newline, or the line
// was full), so the desktop can keep a scrollback. The line being written
// now comes from terminal_cur_line.
PX_LATE5 void desk_line(const char* s) {
    if (!dm) return;
    uint64_t fl = spin_lock_irqsave(&tap_lock);
    for (int i = 0; s[i] && i < 255; i++) tap_buf[tap_head++ % TAP_SIZE] = s[i];
    tap_buf[tap_head++ % TAP_SIZE] = '\n';
    spin_unlock_irqrestore(&tap_lock, fl);
}

PX_LATE5 uint64_t desk_text_pos(void) { return __atomic_load_n(&tap_head, __ATOMIC_ACQUIRE); }

// Bytes of the stream after *pos (at most len): the oldest kept byte if
// *pos fell out of the window. Returns the count and moves *pos.
PX_LATE5 uint32_t desk_text_take(char* out, uint32_t len, uint64_t* pos) {
    if (!dm) return 0;
    uint64_t fl = spin_lock_irqsave(&tap_lock);
    uint64_t h = tap_head, p = *pos;
    if (p > h) p = h;
    if (h - p > TAP_SIZE) p = h - TAP_SIZE;
    uint32_t n = 0;
    while (p < h && n < len) out[n++] = tap_buf[p++ % TAP_SIZE];
    spin_unlock_irqrestore(&tap_lock, fl);
    *pos = p;
    return n;
}

// The program with the screen is still running
PX_LATE5 int desk_on(void) {
    int pid = __atomic_load_n(&desk_pid, __ATOMIC_ACQUIRE);
    if (!pid) return 0;
    if (sched_alive_late(pid)) return 1;
    if (__atomic_compare_exchange_n(&desk_pid, &pid, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        ac97_release(pid);
    write_serial(PX_STRL5("[DESK] ended\n"));
    return 0;
}

PX_LATE5 int desk_owner(void) { return desk_on() ? desk_pid : 0; }

// DESK_OWN: pid takes the screen unless a living program has it
PX_LATE5 long desk_take(int pid) {
    if (desk_on() && desk_pid != pid) return -16;   // EBUSY
    __atomic_store_n(&desk_pid, pid, __ATOMIC_RELEASE);
    ac97_claim(pid);
    return 0;
}

// DESK_TYPE: queue keys; core 0 runs them like keys from the keyboard
PX_LATE5 long desk_type(const char* s, uint32_t n) {
    if (!dm) return 0;
    uint64_t fl = spin_lock_irqsave(&inj_lock);
    uint32_t put = 0;
    while (put < n) {
        uint32_t next = (inj_head + 1) % INJ_SIZE;
        if (next == inj_tail) break;
        inj_buf[inj_head] = s[put++];
        inj_head = next;
    }
    spin_unlock_irqrestore(&inj_lock, fl);
    if (!put) return 0;
    if (cpus_online > 1 && this_cpu() != &cpus[0]) {
        __atomic_fetch_or(&cpus[0].svc_req, SMP_SVC_DESK, __ATOMIC_RELEASE);
        lapic_send_ipi(cpus[0].lapic_id, LAPIC_RESCHED_VECTOR);
    } else {
        // core 0 itself (one core: no interrupt to send): run them here with
        // interrupts off, as the keyboard's interrupt would
        uint64_t f = irq_save();
        desk_serve();
        irq_restore(f);
    }
    return put;
}

// Core 0, with interrupts off (the IPI): the queued keys into the console
PX_LATE5 void desk_serve(void) {
    char tmp[64];
    if (!dm) return;
    for (;;) {
        uint32_t n = 0;
        uint64_t fl = spin_lock_irqsave(&inj_lock);
        while (inj_tail != inj_head && n < sizeof tmp) {
            tmp[n++] = inj_buf[inj_tail];
            inj_buf[inj_tail] = 0;          // a password typed here doesn't stay
            inj_tail = (inj_tail + 1) % INJ_SIZE;
        }
        spin_unlock_irqrestore(&inj_lock, fl);
        if (!n) return;
        for (uint32_t i = 0; i < n; i++) users_key(tmp[i]);
        memset(tmp, 0, sizeof tmp);
    }
}

// Start /DESKTOP.ELF with the keys, the pointer and the screen
PX_LATE5 static void desk_start(void) {
    smp_desk_hook = desk_serve;
    if (!fb || desk_on()) return;
    uint32_t cl, sz;
    if (!fat32_find_file(PX_STRL5("/DESKTOP.ELF"), &cl, &sz)) return;
    if (!dm) {
        desk_mem_t* m = (desk_mem_t*)kmalloc(sizeof *m);
        if (!m) return;
        memset(m, 0, sizeof *m);
        dm = m;
        terminal_desk_seed();              // what the console shows now starts the scrollback
    }
    process_t* p = spawn_elf_process(PX_STRL5("/DESKTOP.ELF"), NULL);
    if (!p) return;
    p->uid = 0;
    p->caps = CAP_FS_READ | CAP_FS_WRITE | CAP_SPAWN | CAP_NET;
    app_finish(p);
    handle_desk_give(p);
    sched_add(p);
    write_serial(PX_STRL5("[DESK] started the desktop\n"));
}

// graphics_compose: 1 when the desktop has the screen (the console draws
// nothing). The first compose after boot starts the desktop, unless
// /EFI/NODESK is on the disk (tests and the console-only setup).
PX_LATE5 int desk_compose_check(void) {
    if (desk_tries == 0 && fat32_up_late()) {
        desk_tries = 1;
        uint32_t cl, sz;
        if (fat32_find_file(PX_STRL5("/EFI/NODESK"), &cl, &sz))
            write_serial(PX_STRL5("[DESK] off\n"));
        else
            desk_start();
    }
    if (desk_again) { desk_again = 0; desk_start(); }
    return desk_on();
}

// F12, from the keyboard interrupt. The desktop had the screen: it loses
// it now (its keys and pointer handles were just taken back, so it ends
// at its next read), and the console draws again. Nobody had the keys:
// the desktop again, on the next compose.
PX_LATE5 int desk_attention(int had) {
    if (desk_on()) {
        int pid = __atomic_exchange_n(&desk_pid, 0, __ATOMIC_ACQ_REL);
        ac97_release(pid);
        write_serial(PX_STRL5("[DESK] F12\n"));
        return 1;
    }
    if (!had && fb) desk_again = 1;
    return 0;
}

PX_LATE5 void desk_info(px_desk_info_t* d) {
    memset(d, 0, sizeof *d);
    d->cpus = (uint32_t)cpu_count;
    d->online = (uint32_t)cpus_online;
    for (int i = 0; i < cpu_count && i < DESK_MAX_CPU; i++) d->load[i] = cpus[i].load;
    d->mem_total = (uint64_t)pmm_total_late() * 4096;
    d->mem_free = (uint64_t)pmm_free_page_count() * 4096;
    d->uptime_ms = sched_now_ms();
    fat32_space_late(&d->disk_free, &d->disk_total);
    net_info_t ni;
    net_info_late(&ni);
    d->ip = ni.ip;
    d->net_up = ni.dhcp_done;
    d->rx = ni.rx;
    d->tx = ni.tx;
    users_desk_info(d);
    d->asking = consent_asking;
    d->stage = 68;
    d->text_pos = desk_text_pos();
}

PX_LATE5 px_desk_proc_t* desk_procs_buf(void) { return dm ? dm->procs : NULL; }
