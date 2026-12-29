// Multicore scheduler, one run queue per core (Rabbit Hop stage 2).
//
// Every program has a home core. Only the home core touches its run queue
// and its sleep list, always with interrupts off, so switching programs,
// yielding, sleeping and waking take no lock at all (Local Hop). When a
// program has to go to another core - it was just started, or the planner
// moved it - it is pushed onto that core's inbox, a lock-free list, and the
// core is woken with an IPI (Cross Hop). The core empties its inbox the next
// time it schedules.
//
// The Hail Mary planner (hailmary.c) runs on the boot CPU about once a
// second and whenever a program starts or ends. It decides which cores each
// program may use and picks a home for it; it never touches another core's
// queues, it only writes want_home and asks that core to look (cpu->scan).
// The list of all programs is behind proc_lock, which only the planner,
// ps, kill, start and the reaper take.
//
// Cores other than core 0 have no periodic tick (Sleep Hop): the LAPIC
// timer is armed once, 10 ms ahead while programs take turns, 250 ms ahead
// while one program has the core, and not at all while the core is idle -
// but never later than its next sleeper is due, so a nap ends on time.
//
// A core switching away from a program is still on that program's kernel
// stack until the interrupt stub has moved to the next stack. on_cpu stays 1
// until then (the stub clears it via cpu->switch_from); a core that receives
// the program waits for that, and the reaper never frees it before.
#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "gdt.h"
#include "idt.h"
#include "smp.h"
#include "spinlock.h"
#include "hailmary.h"
#include "sched_plan.h"
#include "sched.h"
#include "chacha_fast.h"
#include "futex.h"
#include "syscall.h"
#include "lapic.h"
#include "net.h"
#include "fcache.h"
#include "kstack.h"
#include "px_cold.h"
#include "desk.h"

spinlock_t proc_lock __attribute__((aligned(64))) = SPINLOCK_INIT;   // all_procs and the planner's state
static process_t* all_procs = NULL;
static int next_pid = 1;

static hm_state_t hm_state = { 0, 0, 1 };  // core 0 is handed out last
static volatile int plan_dirty = 0;     // a program started or ended
static volatile int dead_pending = 0;   // programs waiting to be freed
static uint64_t last_plan_tsc = 0;
static uint64_t last_crowd_tsc = 0;
static uint32_t home_count[SMP_MAX_CPUS]; // shared programs homed on each core (planner)

#define PLAN_PERIOD_MS 1000
#define MIN_WINDOW_MS  250
#define CROWD_MS       250    // a quick plan when work queues next to an idle core, at most this often
#define SLICE_MS       10
#define ALONE_MS       250

static inline uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t tsc_ms(void) { return tsc_per_ms ? tsc_per_ms : 1000000; }

// Milliseconds since boot, to the cycle: from the TSC once it is calibrated,
// from the PIT count (55 ms steps) before that
uint64_t sched_now_ms(void) {
    uint64_t m = __atomic_load_n(&tsc_ms_mult, __ATOMIC_ACQUIRE);
    if (!m) return timer_ticks * 54925 / 1000; // PIT runs at 18.2065 Hz
    return (uint64_t)(((unsigned __int128)(rdtsc() - tsc_boot) * m) >> 64);
}

// Every core runs programs. Core 0 also takes the device interrupts and
// keeps the books (planning, freeing), so the planner gives it out last.
static uint64_t program_pool(void) {
    return smp_ap_mask() | 1;
}

#define irq_off irq_save

// --- Cross Hop: handing a program to another core ---------------------------

// Push onto core c's inbox. Any core may call this; it never waits.
static void inbox_push(struct cpu* c, process_t* p) {
    process_t* old = __atomic_load_n(&c->inbox, __ATOMIC_RELAXED);
    do {
        p->next = old;
    } while (!__atomic_compare_exchange_n(&c->inbox, &old, p, 1,
                                          __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}

// Give program p to core `to` (its new home) and wake that core
static void send_home(process_t* p, int to) {
    p->home = to;
    inbox_push(&cpus[to], p);
    if (&cpus[to] != this_cpu()) smp_kick(to);
}

// --- Local Hop: this core's own queues (interrupts off) ---------------------

static void rq_push(struct cpu* c, process_t* p) {
    p->next = NULL;
    if (c->rq_tail) c->rq_tail->next = p; else c->rq_head = p;
    c->rq_tail = p;
}

// Disk Hop: a program whose disk read just finished goes first, so the next
// read starts at once and the disk is not left idle until the next tick
static void rq_push_front(struct cpu* c, process_t* p) {
    p->next = c->rq_head;
    c->rq_head = p;
    if (!c->rq_tail) c->rq_tail = p;
}

static process_t* rq_pop(struct cpu* c) {
    process_t* p = c->rq_head;
    if (p) {
        c->rq_head = p->next;
        if (!c->rq_head) c->rq_tail = NULL;
        p->next = NULL;
    }
    return p;
}

// Sleepers are kept soonest first, so waking only looks at the front
static void sleep_insert(struct cpu* c, process_t* p) {
    process_t** link = &c->sleepers;
    while (*link && (*link)->wake_tsc <= p->wake_tsc) link = &(*link)->next;
    p->next = *link;
    *link = p;
}

static void mark_dead(process_t* p) {
    // A thread stops counting against its program's limit when it ends, not
    // when the boot CPU gets round to freeing it: a program that creates and
    // joins threads quickly would otherwise hit the limit with dead ones
    if (p->group && __atomic_exchange_n(&p->counted_dead, 1, __ATOMIC_ACQ_REL) == 0)
        __atomic_fetch_sub(&p->group->threads, 1, __ATOMIC_ACQ_REL);
    p->state = TASK_DEAD;
    __atomic_store_n(&dead_pending, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&plan_dirty, 1, __ATOMIC_RELEASE);
}

// Take a program that arrived here (new, moved, or forwarded): drop it if
// it was killed, pass it on if the planner wants it elsewhere, else file it.
static void settle(struct cpu* c, process_t* p) {
    if (p->killed && !p->kill_hold) { mark_dead(p); return; }
    int want = __atomic_load_n(&p->want_home, __ATOMIC_ACQUIRE);
    if (want != c->index) { send_home(p, want); return; }
    p->home = c->index;
    if (p->state == TASK_SLEEPING && !__atomic_load_n(&p->wake_flag, __ATOMIC_ACQUIRE))
        sleep_insert(c, p);
    else { p->state = TASK_READY; rq_push(c, p); }
}

// Empty the inbox into this core's queues, oldest arrival first
static void drain_inbox(struct cpu* c) {
    if (!__atomic_load_n(&c->inbox, __ATOMIC_RELAXED)) return;
    process_t* p = __atomic_exchange_n(&c->inbox, NULL, __ATOMIC_ACQUIRE);
    process_t* rev = NULL;          // the inbox is newest first
    while (p) { process_t* n = p->next; p->next = rev; rev = p; p = n; }
    while (rev) { process_t* n = rev->next; settle(c, rev); rev = n; }
}

// Wake every sleeper whose time has come
static void wake_due(struct cpu* c, uint64_t now) {
    while (c->sleepers && c->sleepers->wake_tsc <= now) {
        process_t* p = c->sleepers;
        c->sleepers = p->next;
        p->sleep_tsc += now - p->sleep_start_tsc;
        p->state = TASK_READY;
        if (p->disk_sleep) rq_push_front(c, p); else rq_push(c, p);
    }
}

// Event Hop: pull the sleepers someone woke early off the sleep list
static void wake_flagged(struct cpu* c, uint64_t now) {
    process_t** link = &c->sleepers;
    while (*link) {
        process_t* p = *link;
        if (!__atomic_load_n(&p->wake_flag, __ATOMIC_ACQUIRE)) { link = &p->next; continue; }
        *link = p->next;
        p->sleep_tsc += now - p->sleep_start_tsc;
        p->state = TASK_READY;
        if (p->disk_sleep) rq_push_front(c, p); else rq_push(c, p);
    }
}

// Someone killed one of our programs or the planner moved one: look over
// the run queue and the sleep list and let settle() sort each one again.
static void rescan(struct cpu* c) {
    process_t* list = c->rq_head;
    c->rq_head = c->rq_tail = NULL;
    while (list) { process_t* n = list->next; settle(c, list); list = n; }
    list = c->sleepers;
    c->sleepers = NULL;
    while (list) { process_t* n = list->next; settle(c, list); list = n; }
}

// Charge the program running here for the time since this core last switched
static void charge(struct cpu* c, uint64_t now) {
    uint64_t prev = c->acct_tsc;
    c->acct_tsc = now;
    if (!prev || !c->current || now < prev) return;
    uint64_t d = now - prev;
    c->current->run_tsc += d;
    c->busy_tsc += d;
}

// Sleep Hop: arm the timer for the next moment this core must decide
// something, and no sooner
static void pick_timer(struct cpu* c, process_t* running, uint64_t now) {
    uint64_t want = 0;
    if (c->index == 0) {
        // Core 0 keeps the PIT for the GUI and the clock, but the PIT only
        // comes every 55 ms. Its own LAPIC timer covers anything due sooner:
        // a sleeper's wake time and a fair 10 ms slice when programs queue.
        if (c->rq_head) want = now + SLICE_MS * tsc_ms();
        if (c->sleepers) {
            uint64_t w = c->sleepers->wake_tsc;
            if (w <= now) w = now + 1;
            if (!want || w < want) want = w;
        }
        if (want && want - now >= PIT_TICK_MS * tsc_ms()) want = 0;
        if (!want) return;      // the PIT is soon enough; a stale shot is harmless
        if (c->timer_deadline > now && c->timer_deadline <= want) return;
        smp_timer_oneshot(want - now);
        c->timer_deadline = want;
        return;
    }
    if (c->rq_head) { want = now + SLICE_MS * tsc_ms(); c->timer_mode = SMP_TIMER_FAST; }
    else if (running) { want = now + ALONE_MS * tsc_ms(); c->timer_mode = SMP_TIMER_SLOW; }
    else c->timer_mode = SMP_TIMER_OFF;
    if (c->sleepers) {
        uint64_t w = c->sleepers->wake_tsc;
        if (w <= now) w = now + 1;
        if (!want || w < want) want = w;
    }
    if (!want) {
        if (c->timer_deadline) { smp_timer_oneshot(0); c->timer_deadline = 0; }
        return;
    }
    // An earlier interrupt is already on its way: keep it
    if (c->timer_deadline > now && c->timer_deadline <= want) return;
    smp_timer_oneshot(want - now);
    c->timer_deadline = want;
}

// --- Process lifetime -------------------------------------------------------

void sched_init_process(process_t* p, const char* name) {
    memset(p, 0, sizeof(*p));
    p->id = __atomic_fetch_add(&next_pid, 1, __ATOMIC_RELAXED);
    p->state = TASK_READY;
    p->cpu = -1;
    int i = 0;
    while (name && name[i] && i < 12) { p->name[i] = name[i]; i++; }
    p->uid = 0;
    p->caps = CAP_ALL;
    // Default x87/SSE state: x87 control word 0x37F, MXCSR 0x1F80. The xsave
    // header (bytes 512..575) stays zero: every other register starts clean.
    p->fpu = (uint8_t*)(((uintptr_t)p->fpu_raw + 63) & ~(uintptr_t)63);
    *(uint16_t*)&p->fpu[0] = 0x037F;
    *(uint32_t*)&p->fpu[24] = 0x1F80;
}

// The core in mask with the fewest shared programs homed on it. On a tie
// another core wins over core 0, which also has the interrupts.
static int least_loaded(uint64_t mask) {
    int best = -1;
    for (int k = 1; k <= cpu_count && k <= 64; k++) {
        int i = k % cpu_count;  // cores 1, 2, ..., then 0
        if (i >= 64 || !((mask >> i) & 1)) continue;
        if (best < 0 || home_count[i] < home_count[best]) best = i;
    }
    return best < 0 ? 0 : best;
}

void sched_add(process_t* p) {
    uint64_t now = rdtsc();
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    // Hail Mary: a new program is assumed to want a whole core. A new thread
    // is not: thread pools start many that mostly wait, and giving each of
    // them a core of its own before they are measured crowds the real
    // workers onto one shared core for the first plan period.
    p->demand = (p->group && p->group != p) ? HM_NEW_THREAD : HM_NEW_DEMAND;
    p->pl_win_start = now;
    p->mask = hm_state.spawn_mask ? hm_state.spawn_mask : program_pool();
    int home = least_loaded(p->mask);
    home_count[home]++;
    p->home = p->want_home = home;
    p->all_next = all_procs;
    all_procs = p;
    p->state = TASK_READY;
    plan_dirty = 1;
    spin_unlock_irqrestore(&proc_lock, fl);
    send_home(p, home);
    // Homed on the core that is creating it (a new thread next to its
    // creator): no IPI comes, and the creator may hold the core on a long
    // alone-timer. Cut that to one slice so the newcomer gets a turn soon.
    // Interrupts stay off from the look to the store: the scheduler could
    // otherwise run in between (and move this program to another core), arm
    // or stop this core's timer, and then find timer_deadline promising an
    // interrupt that will never come. A sleeper there would never wake.
    uint64_t fl2 = irq_off();
    struct cpu* me = this_cpu();
    if (home == me->index && me->current) {
        uint64_t t = rdtsc(), want = t + SLICE_MS * tsc_ms();
        if (!me->timer_deadline || me->timer_deadline <= t || me->timer_deadline > want) {
            if (me->index != 0) me->timer_mode = SMP_TIMER_FAST;
            smp_timer_oneshot(want - t);
            me->timer_deadline = want;
        }
    }
    irq_restore(fl2);
}

// Free the user half of a page table tree and the PML4 itself
static void free_user_space(uint64_t pml4_phys) {
    uint64_t* pml4 = (uint64_t*)(pml4_phys + HHDM_OFFSET);
    for (int i = 0; i < 256; i++) {
        if (!(pml4[i] & PTE_PRESENT)) continue;
        uint64_t* pdpt = (uint64_t*)((pml4[i] & 0x000FFFFFFFFFF000ULL) + HHDM_OFFSET);
        for (int j = 0; j < 512; j++) {
            if (!(pdpt[j] & PTE_PRESENT) || (pdpt[j] & PTE_HUGE)) continue;
            uint64_t* pd = (uint64_t*)((pdpt[j] & 0x000FFFFFFFFFF000ULL) + HHDM_OFFSET);
            for (int k = 0; k < 512; k++) {
                if (!(pd[k] & PTE_PRESENT)) continue;
                if (pd[k] & PTE_HUGE) {       // a program's 2 MB page
                    if ((pd[k] & PTE_USER) && !(pd[k] & PTE_SHARED))
                        pmm_free_2m((void*)(pd[k] & 0x000FFFFFFFE00000ULL));
                    continue;
                }
                uint64_t* pt = (uint64_t*)((pd[k] & 0x000FFFFFFFFFF000ULL) + HHDM_OFFSET);
                for (int l = 0; l < 512; l++) {
                    if ((pt[l] & PTE_PRESENT) && !(pt[l] & PTE_SHARED)) pmm_free_page((void*)(pt[l] & 0x000FFFFFFFFFF000ULL));
                }
                pmm_free_page((void*)(pd[k] & 0x000FFFFFFFFFF000ULL));
            }
            pmm_free_page((void*)(pdpt[j] & 0x000FFFFFFFFFF000ULL));
        }
        pmm_free_page((void*)(pml4[i] & 0x000FFFFFFFFFF000ULL));
    }
    pmm_free_page((void*)pml4_phys);
}

static inline void load_kernel_cr3(struct cpu* c) {
    __asm__ volatile("mov %0, %%cr3" : : "r"((uint64_t)kernel_pml4 - HHDM_OFFSET) : "memory");
    __atomic_store_n(&c->live_cr3, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&c->lazy_mm, NULL, __ATOMIC_RELEASE);
}

// An idle core lets go of a program's page tables once that program ended
static void drop_lazy_if_dead(struct cpu* c) {
    process_t* l = (process_t*)c->lazy_mm;
    if (l && l->state == TASK_DEAD) load_kernel_cr3(c);
}

// Some core still has p's page tables loaded while idle: ask it to let go
static int lazy_holder(process_t* p, int self) {
    for (int i = 0; i < cpu_count && i < SMP_MAX_CPUS; i++) {
        if (__atomic_load_n(&cpus[i].lazy_mm, __ATOMIC_ACQUIRE) == p) {
            if (i != self) smp_kick(i);
            return 1;
        }
    }
    return 0;
}

// Some thread of leader g is still on the list (proc_lock held)
static int has_threads(process_t* g) {
    for (process_t* q = all_procs; q; q = q->all_next)
        if (q->group == g) return 1;
    return 0;
}

// Free programs that have ended and that no core is still standing on
// (boot CPU, proc_lock held)
static void reap_dead(void) {
    __atomic_store_n(&dead_pending, 0, __ATOMIC_RELAXED);
    process_t** link = &all_procs;
    while (*link) {
        process_t* p = *link;
        if (p->state == TASK_DEAD) {
            if (__atomic_load_n(&p->on_cpu, __ATOMIC_ACQUIRE) || lazy_holder(p, 0) ||
                (!p->group && has_threads(p))) {
                dead_pending = 1;   // try again next tick (a leader goes after its threads)
            } else {
                *link = p->all_next;
                net_forget(p);          // killed while it waited for a frame
                // Only a program's end is logged: the serial port is slow
                // (each byte waits on the UART) and proc_lock is held here,
                // so a line per thread held up every pthread_create
                if (!p->group) {
                    write_serial("[EXIT] "); write_serial(p->name);
                    write_serial(" run "); write_serial_hex(p->run_tsc);
                    write_serial(" sleep "); write_serial_hex(p->sleep_tsc);
                    write_serial("\n");
                }
                futex_forget(p);
                if (p->group) {         // a thread: the leader owns the rest
                    if (p->kernel_stack) kstack_free(p->kernel_stack);
                    kfree(p);
                    continue;
                }
                for (int i = 0; i < MAX_FD; i++) {
                    if (p->fds[i].is_open) {
                        kfree(p->fds[i].data);
                        kfree(p->fds[i].wbuf);   // killed before it closed: dropped
                        kfree(p->fds[i].wpath);
                        fcache_put(p->fds[i].fc);
                    }
                }
                // Its page tables are gone below; the cache pages they mapped
                // (marked shared, so not freed with them) are let go here
                for (int i = 0; i < 16; i++) fcache_put(p->maps[i].fc);
                fcache_put(p->exe_fc);
                if (p->cr3) free_user_space(p->cr3);
                if (p->kernel_stack) kstack_free(p->kernel_stack);
                kfree(p);
                continue;
            }
        }
        link = &p->all_next;
    }
}

// --- Hail Mary planning (boot CPU, proc_lock held) --------------------------

// CPU time of p so far, counting the slice it is in right now
static uint64_t run_estimate(process_t* p, uint64_t now) {
    uint64_t t = p->run_tsc;
    if (p->state == TASK_RUNNING && p->cpu >= 0) {
        struct cpu* c = &cpus[p->cpu];
        uint64_t since = c->acct_tsc;
        if (c->current == p && since && now > since) t += now - since;
    }
    return t;
}

static uint64_t sleep_estimate(process_t* p, uint64_t now) {
    uint64_t t = p->sleep_tsc;
    if (p->state == TASK_SLEEPING && now > p->sleep_start_tsc) t += now - p->sleep_start_tsc;
    return t;
}

static void replan(uint64_t now) {
    static hm_task_t tasks[SCHED_MAX_CPUS];
    static process_t* procs[SCHED_MAX_CPUS];
    uint64_t pool = program_pool();
    uint64_t per_ms = tsc_ms();
    int periodic = now - last_plan_tsc >= PLAN_PERIOD_MS * per_ms;

    // Core busy % and interrupt rate since the last periodic plan. Read
    // only: each core keeps its own counters.
    if (periodic) {
        uint64_t window = now - last_plan_tsc;
        for (int i = 0; i < cpu_count; i++) {
            struct cpu* c = &cpus[i];
            uint64_t busy = c->busy_tsc;
            uint64_t since = c->acct_tsc;
            if (c->current && since && now > since) busy += now - since;
            uint64_t d = busy > c->busy_mark ? busy - c->busy_mark : 0;
            c->busy_mark = busy;
            uint64_t load = window ? d * 100 / window : 0;
            c->load = load > 100 ? 100 : (uint32_t)load;
            uint64_t t = c->ticks;
            c->irq_rate = window ? (uint32_t)((t - c->ticks_mark) * 1000 * per_ms / window) : 0;
            c->ticks_mark = t;
        }
        last_plan_tsc = now;
    }

    int n = 0;
    for (process_t* p = all_procs; p; p = p->all_next) {
        if (p->state == TASK_DEAD) continue;
        // What it wanted over its window: time alive minus time asleep
        uint64_t alive = now - p->pl_win_start;
        if (alive >= MIN_WINDOW_MS * per_ms) {
            uint64_t run = run_estimate(p, now), slept = sleep_estimate(p, now);
            uint64_t dr = run > p->pl_run_mark ? run - p->pl_run_mark : 0;
            uint64_t ds = slept > p->pl_sleep_mark ? slept - p->pl_sleep_mark : 0;
            if (ds > alive) ds = alive;
            p->demand = hailmary_rise(p->demand, hailmary_sample(alive / per_ms, ds / per_ms));
            uint64_t used = dr * 100 / alive;
            p->usage = hailmary_smooth(p->usage, used > 100 ? 100 : (uint32_t)used);
            p->pl_win_start = now;
            p->pl_run_mark = run;
            p->pl_sleep_mark = slept;
        }
        if (n < SCHED_MAX_CPUS) {
            procs[n] = p;
            tasks[n].demand = p->demand;
            tasks[n].heavy = p->heavy;
            tasks[n].dedicated = p->dedicated;
            tasks[n].mask = p->mask;
            n++;
        } else {
            p->mask = hm_state.spawn_mask ? hm_state.spawn_mask : pool;
        }
    }

    hailmary_plan(pool, tasks, n, &hm_state);

    for (int i = 0; i < n; i++) {
        process_t* p = procs[i];
        if (p->mask != tasks[i].mask || p->dedicated != tasks[i].dedicated) {
            write_serial("[HailMary] PID "); write_serial_hex((uint64_t)p->id);
            write_serial(tasks[i].dedicated ? " own core " : " shared cores ");
            write_serial_hex(tasks[i].mask);
            write_serial(" demand "); write_serial_hex(tasks[i].demand);
            write_serial("\n");
        }
        p->mask = tasks[i].mask;
        p->heavy = tasks[i].heavy;
        p->dedicated = tasks[i].dedicated;
    }

    // Homes. A program with its own core lives there. Shared programs stay
    // where they are while that core is still shared and not over its fair
    // share; the rest go to the shared core with the fewest.
    uint64_t shared_cores = 0;
    int shared_progs = 0;
    for (int i = 0; i < SMP_MAX_CPUS; i++) home_count[i] = 0;
    for (int i = 0; i < n; i++) {
        if (!procs[i]->dedicated) { shared_cores |= procs[i]->mask; shared_progs++; }
    }
    int ncores = __builtin_popcountll(shared_cores);
    uint32_t cap = ncores ? (uint32_t)((shared_progs + ncores - 1) / ncores) : 0;
    static int8_t keep[SCHED_MAX_CPUS];
    for (int i = 0; i < n; i++) {
        process_t* p = procs[i];
        int w = p->want_home;
        keep[i] = 0;
        if (p->dedicated) continue;
        if (w >= 0 && w < 64 && ((p->mask >> w) & 1) && home_count[w] < cap) {
            home_count[w]++;
            keep[i] = 1;
        }
    }
    for (int i = 0; i < n; i++) {
        process_t* p = procs[i];
        int target;
        if (p->dedicated && p->mask) target = __builtin_ctzll(p->mask);
        else if (keep[i] || p->dedicated) continue;
        else { target = least_loaded(p->mask); home_count[target]++; }
        if (target == p->want_home) continue;
        __atomic_store_n(&p->want_home, target, __ATOMIC_RELEASE);
        // Its home core moves it; that may be the core it is on right now
        int from = p->home;
        cpus[from].scan = 1;
        if (p->state == TASK_RUNNING && p->cpu >= 0) cpus[p->cpu].scan = 1;
        smp_kick(from);
        if (p->state == TASK_RUNNING && p->cpu >= 0) smp_kick(p->cpu);
    }
    plan_dirty = 0;
}

// --- Switching ----------------------------------------------------------------

static inline void fpu_save(process_t* p) {
    if (fpu_xcr0) {
        // xsaveopt skips the sets that did not change since this area was loaded
        if (cpu_has(CPUF_XSAVEOPT))
            __asm__ volatile("xsaveopt64 (%0)" : : "r"(p->fpu), "a"(-1), "d"(-1) : "memory");
        else
            __asm__ volatile("xsave64 (%0)" : : "r"(p->fpu), "a"(-1), "d"(-1) : "memory");
        return;
    }
    __asm__ volatile("fxsave64 (%0)" : : "r"(p->fpu) : "memory");
}

static inline void fpu_load(process_t* p) {
    if (fpu_xcr0) {
        __asm__ volatile("xrstor64 (%0)" : : "r"(p->fpu), "a"(-1), "d"(-1) : "memory");
        return;
    }
    __asm__ volatile("fxrstor64 (%0)" : : "r"(p->fpu) : "memory");
}

// Lazy FPU (Lazy Hop for the 512-byte SSE/x87 state). A switch no longer
// saves and loads that state. It sets CR0.TS instead; a program that then
// touches SSE or x87 traps once (#NM) and only then gets its state loaded.
// The state is saved when its owner leaves the core, so a program can move
// to another core freely. The kernel itself never touches SSE
// (-mgeneral-regs-only), and integer-only programs never pay at all.
static inline void fpu_leave(struct cpu* c, process_t* p) {
    if (c->fpu_live == p) {
        fpu_save(p);
        c->fpu_live = NULL;
    }
}

// Make the next SSE/x87 instruction on this core trap
static inline void fpu_arm(struct cpu* c) {
    if (!c->ts_set) {
        uint64_t cr0;
        __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
        __asm__ volatile("mov %0, %%cr0" : : "r"(cr0 | 8) : "memory");
        c->ts_set = 1;
    }
}

// Stage 56 (Fast Hop): the kernel borrows the vector registers on this core
// (crypto/chacha_fast.c). Interrupts go off; the state of the program whose
// registers these are is saved to its own area and no longer counts as
// loaded, so its next vector instruction traps and loads it back (after
// sched_simd_end sets CR0.TS again). Out of line and cold: nothing on a hot
// path calls it.
PX_COLD uint64_t sched_simd_begin(void) {
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) : : "memory");
    struct cpu* c = this_cpu();
    __asm__ volatile("clts" ::: "memory");
    c->ts_set = 0;
    if (c->fpu_live) {
        fpu_save(c->fpu_live);
        c->fpu_live = NULL;
    }
    return fl;
}

PX_COLD void sched_simd_end(uint64_t fl) {
    fpu_arm(this_cpu());
    if (fl & 0x200) __asm__ volatile("sti" ::: "memory");
}

// #NM: the program on this core used SSE/x87 for the first time this turn
void sched_fpu_trap(void) {
    struct cpu* c = this_cpu();
    __asm__ volatile("clts" ::: "memory");
    c->ts_set = 0;
    c->fpu_traps++;
    process_t* p = c->current;
    if (p && c->fpu_live != p) {
        fpu_load(p);
        c->fpu_live = p;
    }
}

// Work waits on one core while another core of the pool has nothing at all
// (a thread pool that just started, its threads all on the shared core and
// the core of a thread that went to sleep left empty). The periodic plan
// would see it within a second or two; this asks for a plan at the next
// measuring window instead. Lock-free peeks at other cores: a stale answer
// only moves the plan by one window.
static int crowded(uint64_t now) {
    if (now - last_crowd_tsc < CROWD_MS * tsc_ms()) return 0;
    uint64_t pool = program_pool();
    int waiting = 0, idle = 0;
    for (int i = 0; i < cpu_count && i < 64; i++) {
        if (!((pool >> i) & 1)) continue;
        struct cpu* c = &cpus[i];
        int busy = __atomic_load_n(&c->current_pid, __ATOMIC_RELAXED) != 0;
        int queued = __atomic_load_n(&c->rq_head, __ATOMIC_RELAXED) != NULL ||
                     __atomic_load_n(&c->inbox, __ATOMIC_RELAXED) != NULL;
        if (busy && queued) waiting = 1;
        if (!busy && !queued) idle = 1;
    }
    if (!waiting || !idle) return 0;
    last_crowd_tsc = now;
    return 1;
}

// Lend Hop: this core has more ready work than it can run right now and
// another core of the pool has nothing at all (a thread pool that just
// started, or the core of a program that went to sleep). Hand the one
// waiting longest over at once instead of waiting for the next plan. Only
// the home core takes a program off its own queue, so the run queues stay
// lock-free; the planner may move it back at its next plan, when it has
// measured who needs a core. A program with its own core is never lent.
#define LEND_GAP_US 1000
static uint64_t lend_tsc[SMP_MAX_CPUS];
static uint64_t lends;

static int idle_core(int self) {
    uint64_t pool = program_pool();
    int found = -1;
    for (int k = 1; k <= cpu_count && k <= 64; k++) {
        int i = k % cpu_count;            // cores 1, 2, ..., then 0 (handed out last)
        if (i == self || !((pool >> i) & 1)) continue;
        struct cpu* o = &cpus[i];
        if (!o->online) continue;
        if (__atomic_load_n(&o->current_pid, __ATOMIC_RELAXED) != 0) continue;
        if (__atomic_load_n(&o->rq_head, __ATOMIC_RELAXED) != NULL) continue;
        if (__atomic_load_n(&o->inbox, __ATOMIC_RELAXED) != NULL) continue;
        found = i;
        break;
    }
    return found;
}

static void lend_waiting(struct cpu* c, uint64_t now) {
    process_t* p = c->rq_head;
    if (!p || p->dedicated || p->killed) return;
    if (now - lend_tsc[c->index] < LEND_GAP_US * tsc_ms() / 1000) return;
    int to = idle_core(c->index);
    if (to < 0) return;
    lend_tsc[c->index] = now;
    // The planner may be moving it right now: only lend if it still lives here
    int here = c->index;
    if (!__atomic_compare_exchange_n(&p->want_home, &here, to, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    rq_pop(c);
    lends++;
    send_home(p, to);
}

uint64_t sched_lend_count(void) { return lends; }

uint64_t schedule(uint64_t current_rsp, uint32_t tick_ms) {
    (void)tick_ms;
    struct cpu* c = this_cpu();
    uint64_t now = rdtsc();
    process_t* cur = c->current;
    // Full barrier: `kicked` is cleared before the inbox and wake_scan are
    // read, or a core that saw kicked still set would skip its IPI while
    // this core missed its store (x86 lets a load pass an earlier store)
    __atomic_exchange_n(&c->kicked, 0, __ATOMIC_SEQ_CST);
    charge(c, now);

    drain_inbox(c);
    if (c->scan) { c->scan = 0; rescan(c); }

    // The boot CPU keeps the books: frees ended programs and replans
    if (c->index == 0) {
        int quick = crowded(now);
        if (quick || plan_dirty || dead_pending ||
            now - last_plan_tsc >= PLAN_PERIOD_MS * tsc_ms()) {
            spin_lock(&proc_lock);
            if (dead_pending) reap_dead();
            if (quick || plan_dirty || now - last_plan_tsc >= PLAN_PERIOD_MS * tsc_ms()) replan(now);
            spin_unlock(&proc_lock);
        }
    }

    if (cur) {
        if (cur->killed && !cur->kill_hold && cur->state != TASK_DEAD) mark_dead(cur);
        if (cur->state == TASK_RUNNING || cur->state == TASK_SLEEPING) {
            if (cur->state == TASK_RUNNING) cur->state = TASK_READY;
            int want = __atomic_load_n(&cur->want_home, __ATOMIC_ACQUIRE);
            if (want != c->index) send_home(cur, want);  // the plan moved it
            else if (cur->state == TASK_SLEEPING &&
                     !__atomic_load_n(&cur->wake_flag, __ATOMIC_ACQUIRE)) sleep_insert(c, cur);
            else { cur->state = TASK_READY; rq_push(c, cur); }
        }
        // TASK_DEAD: stays off every list until the reaper frees it
    }
    // Read after `kicked` was cleared above, so a wake that found the core
    // already kicked is still seen here
    if (__atomic_load_n(&c->wake_scan, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&c->wake_scan, 0, __ATOMIC_RELAXED);
        wake_flagged(c, now);
    }
    wake_due(c, now);

    process_t* next;
    for (;;) {
        next = rq_pop(c);
        if (!next) break;
        if (next->killed && !next->kill_hold) { mark_dead(next); continue; }
        int want = __atomic_load_n(&next->want_home, __ATOMIC_ACQUIRE);
        if (want != c->index) { send_home(next, want); continue; }
        break;
    }

    // More waits here than this core can run: lend one to an idle core
    if (next && c->rq_head) lend_waiting(c, now);

    if (next && next == cur) {
        cur->state = TASK_RUNNING;
        pick_timer(c, cur, now);
        return current_rsp;
    }

    if (cur) {
        cur->rsp = current_rsp;
        fpu_leave(c, cur);
        c->switch_from = &cur->on_cpu;   // cleared by the stub after the switch
    } else if (next) {
        c->idle_rsp = current_rsp;
    }

    if (next) {
        // Just handed over by a core that may still be leaving its stack
        while (__atomic_load_n(&next->on_cpu, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
        next->state = TASK_RUNNING;
        next->on_cpu = 1;
        next->cpu = c->index;
        c->current = next;
        c->current_pid = next->id;
        uint64_t top = (uint64_t)next->kernel_stack + KERNEL_STACK_SIZE;
        tss_set_rsp0(top);
        c->syscall_stack = top;
        if (c->fpu_live != next) fpu_arm(c);
        // Its tables are still loaded: a sleep ending here, or another thread
        // of the same process
        uint64_t live_cr3;
        __asm__ volatile("mov %%cr3, %0" : "=r"(live_cr3));
        if ((live_cr3 & ~0xFFFULL) == next->cr3) c->cr3_kept++;
        else __asm__ volatile("mov %0, %%cr3" : : "r"(next->cr3) : "memory");
        __atomic_store_n(&c->live_cr3, next->cr3, __ATOMIC_RELEASE);
        if (c->fs_live != next->fs_base) {     // thread pointer (TLS); stage 66: GS for Windows threads
            fs_switch_late(c, next);
            __asm__ volatile(".fill 11, 1, 0x90");   // schedule keeps its size
        }
        __atomic_store_n(&c->lazy_mm, NULL, __ATOMIC_RELEASE);
        pick_timer(c, next, now);
        return next->rsp;
    }

    // Nothing to run here: back to this core's idle loop
    c->current = NULL;
    c->current_pid = 0;
    pick_timer(c, NULL, now);
    if (!cur) { drop_lazy_if_dead(c); return current_rsp; }
    // Work just ran out here: the idle loop stays awake a short while
    // (idle_poll in arch/smp.c), as the next wake often comes right away
    c->idle_since = rdtsc();
    if (cur->state != TASK_DEAD) {
        // Keep its page tables loaded: if it is the next to run here (a sleep
        // ending, say), it comes back with no CR3 reload and a warm TLB
        __atomic_store_n(&c->lazy_mm, cur, __ATOMIC_RELEASE);
    } else {
        load_kernel_cr3(c);
    }
    return c->idle_rsp;
}

uint64_t sched_exit_current(uint64_t current_rsp) {
    struct cpu* c = this_cpu();
    if (c->current) {
        sched_kill_group(c->current);   // a fault in one thread ends the process
        mark_dead(c->current);
    }
    return schedule(current_rsp, 0);
}

void sched_die_if_killed(void) {
    process_t* p = this_cpu()->current;
    if (!p || p->kill_hold || !__atomic_load_n(&p->killed, __ATOMIC_ACQUIRE)) return;
    irq_off();
    for (;;) __asm__ volatile("int %0" : : "i"(SCHED_YIELD_VECTOR));
}

void sched_exit(void) {
    process_t* p = this_cpu()->current;
    irq_off();
    if (p) mark_dead(p);
    // Switch away now, for good
    for (;;) __asm__ volatile("int %0" : : "i"(SCHED_YIELD_VECTOR));
}

void sched_sleep(uint32_t ms) {
    process_t* p = this_cpu()->current;
    if (!p) return;
    uint64_t fl = irq_off();
    uint64_t now = rdtsc();
    __atomic_store_n(&p->wake_flag, 0, __ATOMIC_RELAXED);   // a plain sleep is never cut short
    p->wake_tsc = now + (uint64_t)ms * tsc_ms();
    p->sleep_start_tsc = now;
    p->state = TASK_SLEEPING;
    // Switch away right now. This core (or another, if the plan moves us
    // meanwhile) resumes us here once we are woken.
    __asm__ volatile("int %0" : : "i"(SCHED_YIELD_VECTOR) : "memory");
    irq_restore(fl);
}

int sched_wait(uint32_t ms) {
    process_t* p = this_cpu()->current;
    if (!p) return 0;
    uint64_t fl = irq_off();
    if (__atomic_load_n(&p->wake_flag, __ATOMIC_ACQUIRE)) { irq_restore(fl); return 1; }
    uint64_t now = rdtsc();
    p->wake_tsc = now + (uint64_t)ms * tsc_ms();
    p->sleep_start_tsc = now;
    p->state = TASK_SLEEPING;
    __asm__ volatile("int %0" : : "i"(SCHED_YIELD_VECTOR) : "memory");
    irq_restore(fl);
    return __atomic_load_n(&p->wake_flag, __ATOMIC_ACQUIRE);
}

// Mark p woken and get its home core to look: an IPI to another core, or
// nothing when the caller is that core (an interrupt handler there runs the
// scheduler on its way out). Safe from any core and from interrupts.
void sched_wake(process_t* p) {
    // Both stores are full barriers: the flag must be visible before `home`
    // is read (a core settling p reads the flag after setting home), and
    // wake_scan before `kicked` is read
    __atomic_store_n(&p->wake_flag, 1, __ATOMIC_SEQ_CST);
    int home = __atomic_load_n(&p->home, __ATOMIC_ACQUIRE);
    struct cpu* c = &cpus[home];
    __atomic_store_n(&c->wake_scan, 1, __ATOMIC_SEQ_CST);
    if (c == this_cpu() || !c->online) return;
    smp_kick(home);
}

// Something else could run on this core now (a ready program, one moving
// in, or a sleeper woken). A lock-free peek: a wrong answer only costs a
// wait that spins when it could have slept, or the other way round.
int sched_core_wanted(void) {
    struct cpu* c = this_cpu();
    return c->rq_head || __atomic_load_n(&c->inbox, __ATOMIC_RELAXED) ||
           __atomic_load_n(&c->wake_scan, __ATOMIC_RELAXED);
}

// Direct Hop for yield: when nothing else could run here and nothing is
// waiting for this core's attention, a trip through the scheduler would
// only pick the same program again, so skip it
void sched_yield(void) {
    uint64_t fl = irq_off();
    struct cpu* c = this_cpu();
    process_t* cur = c->current;
    if (!cur) { irq_restore(fl); return; }
    uint64_t now = rdtsc();
    int nothing = !c->rq_head && !__atomic_load_n(&c->inbox, __ATOMIC_ACQUIRE) &&
                  !c->scan && !c->wake_scan && !cur->killed &&
                  __atomic_load_n(&cur->want_home, __ATOMIC_ACQUIRE) == c->index &&
                  (!c->sleepers || c->sleepers->wake_tsc > now) &&
                  (c->index != 0 || (!plan_dirty && !dead_pending &&
                                     now - last_plan_tsc < PLAN_PERIOD_MS * tsc_ms()));
    if (!nothing) __asm__ volatile("int %0" : : "i"(SCHED_YIELD_VECTOR) : "memory");
    irq_restore(fl);
}

// Mark one program killed; its home core (and the core running it) drop it
// at their next look (proc_lock held)
static void kill_one(process_t* p) {
    if (p->state == TASK_DEAD || p->killed) return;
    p->killed = 1;
    int home = p->home, on = p->cpu;
    cpus[home].scan = 1;
    if (home != this_cpu()->index) smp_kick(home);
    if (on >= 0 && on != home && on != this_cpu()->index) smp_kick(on);
}

// Killing any thread of a process kills all of it
static void kill_group_locked(process_t* g) {
    for (process_t* p = all_procs; p; p = p->all_next)
        if (p == g || p->group == g) kill_one(p);
}

void sched_kill_group(process_t* p) {
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    kill_group_locked(proc_group(p));
    spin_unlock_irqrestore(&proc_lock, fl);
}

int sched_kill(int pid) {
    int found = 0;
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    for (process_t* p = all_procs; p; p = p->all_next) {
        if (p->id != pid || p->state == TASK_DEAD) continue;
        found = 1;
        kill_group_locked(proc_group(p));
        break;
    }
    spin_unlock_irqrestore(&proc_lock, fl);
    return found;
}

void sched_quiesce_group(process_t* cur) {
    process_t* g = proc_group(cur);
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    int any = 0;
    for (process_t* p = all_procs; p; p = p->all_next)
        if (p != cur && (p == g || p->group == g)) { kill_one(p); any = 1; }
    spin_unlock_irqrestore(&proc_lock, fl);
    if (!any) return;
    // A killed thread never runs again once it is off its core; wait for
    // the ones still running elsewhere (bounded, in case a core is stuck)
    uint64_t until = rdtsc() + 100 * tsc_ms();
    for (;;) {
        int busy = 0;
        fl = spin_lock_irqsave(&proc_lock);
        for (process_t* p = all_procs; p; p = p->all_next)
            if (p != cur && (p == g || p->group == g) &&
                __atomic_load_n(&p->on_cpu, __ATOMIC_ACQUIRE)) busy = 1;
        spin_unlock_irqrestore(&proc_lock, fl);
        if (!busy || rdtsc() > until) return;
        __asm__ volatile("pause");
    }
}

#define MAX_THREADS 256
long sched_thread_create(uint64_t entry, uint64_t stack, uint64_t arg) {
    process_t* cur = this_cpu()->current;
    process_t* g = proc_group(cur);
    if (!cur || g->killed) return -PX_EINVAL;
    process_t* t = (process_t*)kmalloc(sizeof(process_t));
    if (!t) return -PX_ENOMEM;
    sched_init_process(t, g->name);
    t->kernel_stack = kstack_alloc();
    if (!t->kernel_stack) { kfree(t); return -PX_ENOMEM; }
    // Like a forked thread anywhere else, it starts with the creator's
    // floating point settings (rounding, exception masks and flags in MXCSR)
    struct cpu* c = this_cpu();
    if (c->fpu_live == cur) fpu_save(cur);       // its registers are the newest copy
    memcpy(t->fpu, cur->fpu, fpu_area_size);
    t->group = g;
    t->cr3 = g->cr3;
    t->uid = g->uid;
    t->caps = g->caps;
    struct regs* r = (struct regs*)((uint8_t*)t->kernel_stack + KERNEL_STACK_SIZE - sizeof(struct regs));
    memset(r, 0, sizeof *r);
    r->ss = 0x1B;
    r->cs = 0x23;
    r->rflags = 0x202;
    r->rip = entry;
    r->rsp = (stack & ~0xFULL) - 8;      // as if called: rsp + 8 is 16-byte aligned
    r->rdi = arg;
    t->rsp = (uint64_t)r;
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    int ok = __atomic_load_n(&g->threads, __ATOMIC_ACQUIRE) < MAX_THREADS && !g->killed;
    if (ok) __atomic_fetch_add(&g->threads, 1, __ATOMIC_ACQ_REL);
    spin_unlock_irqrestore(&proc_lock, fl);
    if (!ok) { kstack_free(t->kernel_stack); kfree(t); return -PX_EFULL; }
    long id = t->id;
    sched_add(t);
    return id;
}

PX_SIDE int sched_with_proc(int pid, int (*fn)(process_t*, void*), void* arg) {
    int ret = -2;              // PX_ENOENT
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    for (process_t* p = all_procs; p; p = p->all_next) {
        if (p->id != pid || p->group) continue;
        ret = fn(p, arg);
        break;
    }
    spin_unlock_irqrestore(&proc_lock, fl);
    return ret;
}

int sched_owner(int pid, uint32_t* uid) {
    int found = 0;
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    for (process_t* p = all_procs; p; p = p->all_next) {
        if (p->id != pid || p->state == TASK_DEAD) continue;
        *uid = p->uid;
        found = 1;
        break;
    }
    spin_unlock_irqrestore(&proc_lock, fl);
    return found;
}

int sched_snapshot(sched_info_t* out, int max) {
    int n = 0;
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    uint64_t now = rdtsc();
    for (process_t* p = all_procs; p && n < max; p = p->all_next) {
        if (p->state == TASK_DEAD) continue;
        out[n].id = p->id;
        out[n].state = p->state;
        out[n].cpu = p->cpu;
        out[n].demand = p->demand;
        out[n].usage = p->usage;
        out[n].mask = p->mask;
        out[n].dedicated = p->dedicated;
        out[n].run_ms = run_estimate(p, now) / tsc_ms();
        out[n].uid = p->uid;
        out[n].caps = p->caps;
        memcpy(out[n].name, p->name, sizeof(p->name));
        n++;
    }
    spin_unlock_irqrestore(&proc_lock, fl);
    // Oldest first
    for (int i = 0; i < n / 2; i++) {
        sched_info_t t = out[i]; out[i] = out[n - 1 - i]; out[n - 1 - i] = t;
    }
    return n;
}

int sched_task_count(void) {
    int n = 0;
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    for (process_t* p = all_procs; p; p = p->all_next) if (p->state != TASK_DEAD) n++;
    spin_unlock_irqrestore(&proc_lock, fl);
    return n;
}

// Cores a program's threads can run on: all of them (core 0 too).
// This is what a program is told when it asks how many cores there are, so
// a thread pool (marl, OpenMP, std::thread::hardware_concurrency) makes one
// worker per core it can really use, and no two of them share one core.
int sched_program_cores(void) {
    return __builtin_popcountll(program_pool());
}

void sched_plan_info(uint64_t* shared_mask, uint64_t* spawn_mask) {
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    *shared_mask = hm_state.shared_mask;
    *spawn_mask = hm_state.spawn_mask ? hm_state.spawn_mask : program_pool();
    spin_unlock_irqrestore(&proc_lock, fl);
}

// always_inline: its one caller (spawn_elf_process) took it in up to stage 36;
// stage 37 tipped the inliner the other way, which moved later code
__attribute__((always_inline)) uint64_t create_process_pml4() {
    void* page = pmm_alloc_zeroed();   // user half (0 - 255) starts empty
    if (!page) return 0;
    
    uint64_t* new_pml4 = (uint64_t*)((uint64_t)page + HHDM_OFFSET);
    
    // Copy kernel space entries (256 - 511) from kernel_pml4
    memcpy(&new_pml4[256], &kernel_pml4[256], 256 * sizeof(uint64_t));
    
    return (uint64_t)page; // Return physical address
}

// Stage 42: handle.c calls the scheduler through these, so sched_wait,
// sched_wake and sched_kill stay inlined where they were (and no out-of-line
// copy of them lands in the hot code)
PX_SIDE int sched_wait_side(uint32_t ms) { return sched_wait(ms); }
PX_SIDE void sched_wake_side(process_t* p) { sched_wake(p); }
PX_SIDE int sched_kill_side(int pid) {      // sched_kill's body: its other caller inlines it
    int found = 0;
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    for (process_t* p = all_procs; p; p = p->all_next) {
        if (p->id != pid || p->state == TASK_DEAD) continue;
        found = 1;
        kill_group_locked(proc_group(p));
        break;
    }
    spin_unlock_irqrestore(&proc_lock, fl);
    return found;
}

// Stage 68: is program pid still running (the desktop, gui/desk.c). A copy
// of sched_owner's loop, so that a new caller doesn't change how the
// compiler builds the old ones
PX_LATE5 int sched_alive_late(int pid) {
    int found = 0;
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    for (process_t* p = all_procs; p; p = p->all_next)
        if (p->id == pid && p->state != TASK_DEAD) { found = 1; break; }
    spin_unlock_irqrestore(&proc_lock, fl);
    return found;
}

// Stage 68: the programs for the desktop's System Monitor (DESK_PROCS), in
// its own record, newest first
PX_LATE5 int sched_desk_procs(px_desk_proc_t* out, int max) {
    int n = 0;
    uint64_t fl = spin_lock_irqsave(&proc_lock);
    for (process_t* p = all_procs; p && n < max; p = p->all_next) {
        if (p->state == TASK_DEAD) continue;
        px_desk_proc_t* o = &out[n++];
        o->pid = p->id;
        o->cpu = p->cpu;
        o->state = p->state == TASK_RUNNING ? 1 : p->state == TASK_SLEEPING || p->state == TASK_BLOCKED ? 2 : 0;
        o->uid = p->uid;
        o->usage = p->usage;
        o->demand = p->demand;
        o->run_ms = 0;
        memcpy(o->name, p->name, sizeof p->name);
        o->name[13] = o->name[14] = o->name[15] = 0;
    }
    spin_unlock_irqrestore(&proc_lock, fl);
    return n;
}
