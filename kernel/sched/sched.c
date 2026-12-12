// Multicore scheduler.
//
// One ready queue shared by every core, guarded by sched_lock. Each program
// has a core mask, and a core only takes programs whose mask includes it.
// The masks come from the Hail Mary planner (hailmary.c), which runs on the
// boot CPU about once a second and whenever a program starts or ends: new
// programs are thrown a whole core, then squeezed onto shared cores if they
// turn out to sleep a lot. With other cores online, core 0 runs no programs
// and keeps the GUI, keyboard and mouse.
//
// Cores other than core 0 only tick as often as they must (Sleep Hop):
// 10 ms while more than one program wants the core, 250 ms while one
// program has it to itself, and not at all while it is idle. A core that
// queues work for a sleeping or slowed core wakes it with an IPI.
//
// A core switching away from a program is still on that program's kernel
// stack until the interrupt stub has moved to the next stack. on_cpu stays 1
// until then (the stub clears it via cpu->switch_from), and no other core
// takes or frees a program while on_cpu is set.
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
#include "lapic.h"

static spinlock_t sched_lock = SPINLOCK_INIT;
static process_t* ready_head = NULL;
static process_t* ready_tail = NULL;
static process_t* all_procs = NULL;
static int next_pid = 1;

static hm_state_t hm_state = { 0, 0 };
static int plan_dirty = 0;
static uint64_t last_plan_ms = 0;

#define PLAN_PERIOD_MS 1000
#define MIN_WINDOW_MS  250

uint64_t sched_now_ms(void) {
    return timer_ticks * 54925 / 1000; // PIT runs at 18.2065 Hz
}

static uint64_t program_pool(void) {
    uint64_t aps = smp_ap_mask();
    return aps ? aps : 1; // only core 0 when it is alone
}

// --- Ready queue (sched_lock held) -----------------------------------------

static void enqueue(process_t* p) {
    p->next = NULL;
    if (ready_tail) ready_tail->next = p; else ready_head = p;
    ready_tail = p;
}

// Wake every core in mask whose timer is slowed or off, so a program that
// just became ready doesn't wait for a slow tick (Cross Hop).
static void kick_mask(uint64_t mask) {
    for (int i = 1; i < cpu_count && i < 64; i++) {
        if (((mask >> i) & 1) && cpus[i].timer_mode != SMP_TIMER_FAST) smp_kick(i);
    }
}

// Queue a program that just became ready and wake a core for it
static void enqueue_wake(process_t* p) {
    enqueue(p);
    kick_mask(p->mask ? p->mask : program_pool());
}

// 1 when the queue holds a program this core may run
static int ready_for(struct cpu* c) {
    uint64_t bit = 1ULL << c->index;
    for (process_t* p = ready_head; p; p = p->next) {
        uint64_t mask = p->mask ? p->mask : program_pool();
        if (mask & bit) return 1;
    }
    return 0;
}

static inline uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

// Milliseconds the program on this core ran since the core last switched,
// measured with the TSC so a slowed or stopped timer still counts right.
static uint32_t charge_ms(struct cpu* c, uint32_t tick_ms) {
    if (!tsc_per_ms) return tick_ms;
    uint64_t now = rdtsc();
    uint64_t prev = c->acct_tsc;
    c->acct_tsc = now;
    if (!prev || !c->current || now < prev) {
        c->acct_rem_us = 0;
        return 0;
    }
    uint64_t us = (now - prev) * 1000 / tsc_per_ms + c->acct_rem_us;
    c->acct_rem_us = (uint32_t)(us % 1000);
    return (uint32_t)(us / 1000);
}

// Charge the program running on core c (this core or, from the planner,
// another one) for the time since that core last switched.
static void charge_running(struct cpu* c, uint32_t tick_ms) {
    process_t* cur = c->current;
    uint32_t ran = charge_ms(c, tick_ms);
    if (cur) {
        cur->run_ms += ran;
        cur->win_run_ms += ran;
        c->busy_ms += ran;
    }
}

// Sleep Hop: tick fast only when this core has a choice to make
static void pick_timer(struct cpu* c, process_t* running) {
    if (c->index == 0) return;   // core 0 keeps the PIT for the GUI and the clock
    int mode;
    if (ready_for(c)) mode = SMP_TIMER_FAST;
    else mode = running ? SMP_TIMER_SLOW : SMP_TIMER_OFF;
    smp_set_timer_mode(c, mode);
}

static void queue_remove(process_t* p) {
    process_t* prev = NULL;
    for (process_t* q = ready_head; q; prev = q, q = q->next) {
        if (q != p) continue;
        if (prev) prev->next = q->next; else ready_head = q->next;
        if (ready_tail == q) ready_tail = prev;
        q->next = NULL;
        return;
    }
}

// First program in the queue that may run on this core
static process_t* pick_next(struct cpu* c, process_t* cur) {
    uint64_t bit = 1ULL << c->index;
    process_t* prev = NULL;
    for (process_t* p = ready_head; p; prev = p, p = p->next) {
        uint64_t mask = p->mask ? p->mask : program_pool();
        if (!(mask & bit)) continue;
        if (p->on_cpu && p != cur) continue; // another core is still leaving it
        if (prev) prev->next = p->next; else ready_head = p->next;
        if (ready_tail == p) ready_tail = prev;
        p->next = NULL;
        return p;
    }
    return NULL;
}

// --- Process lifetime -------------------------------------------------------

void sched_init_process(process_t* p, const char* name) {
    memset(p, 0, sizeof(*p));
    p->id = __atomic_fetch_add(&next_pid, 1, __ATOMIC_RELAXED);
    p->state = TASK_READY;
    p->cpu = -1;
    int i = 0;
    while (name && name[i] && i < 12) { p->name[i] = name[i]; i++; }
    // Default x87/SSE state: x87 control word 0x37F, MXCSR 0x1F80
    *(uint16_t*)&p->fpu[0] = 0x037F;
    *(uint32_t*)&p->fpu[24] = 0x1F80;
}

void sched_add(process_t* p) {
    uint64_t now = sched_now_ms();
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    p->demand = HM_NEW_DEMAND;   // Hail Mary: assume it wants a whole core
    p->win_start_ms = now;
    p->mask = hm_state.spawn_mask ? hm_state.spawn_mask : program_pool();
    p->all_next = all_procs;
    all_procs = p;
    p->state = TASK_READY;
    enqueue_wake(p);
    plan_dirty = 1;
    spin_unlock_irqrestore(&sched_lock, fl);
}

// Free the user half of a page table tree and the PML4 itself
static void free_user_space(uint64_t pml4_phys) {
    uint64_t* pml4 = (uint64_t*)(pml4_phys + HHDM_OFFSET);
    for (int i = 0; i < 256; i++) {
        if (!(pml4[i] & PTE_PRESENT)) continue;
        uint64_t* pdpt = (uint64_t*)((pml4[i] & ~0xFFFULL) + HHDM_OFFSET);
        for (int j = 0; j < 512; j++) {
            if (!(pdpt[j] & PTE_PRESENT) || (pdpt[j] & PTE_HUGE)) continue;
            uint64_t* pd = (uint64_t*)((pdpt[j] & ~0xFFFULL) + HHDM_OFFSET);
            for (int k = 0; k < 512; k++) {
                if (!(pd[k] & PTE_PRESENT) || (pd[k] & PTE_HUGE)) continue;
                uint64_t* pt = (uint64_t*)((pd[k] & ~0xFFFULL) + HHDM_OFFSET);
                for (int l = 0; l < 512; l++) {
                    if (pt[l] & PTE_PRESENT) pmm_free_page((void*)(pt[l] & 0x000FFFFFFFFFF000ULL));
                }
                pmm_free_page((void*)(pd[k] & 0x000FFFFFFFFFF000ULL));
            }
            pmm_free_page((void*)(pdpt[j] & 0x000FFFFFFFFFF000ULL));
        }
        pmm_free_page((void*)(pml4[i] & 0x000FFFFFFFFFF000ULL));
    }
    pmm_free_page((void*)pml4_phys);
}

// Free programs that have ended and that no core is still standing on
static void reap_dead(void) {
    process_t** link = &all_procs;
    while (*link) {
        process_t* p = *link;
        if (p->state == TASK_DEAD && !__atomic_load_n(&p->on_cpu, __ATOMIC_ACQUIRE)) {
            *link = p->all_next;
            write_serial("[Sched] Freed PID "); write_serial_hex((uint64_t)p->id); write_serial("\n");
            if (p->cr3) free_user_space(p->cr3);
            if (p->kernel_stack) kfree(p->kernel_stack);
            kfree(p);
            continue;
        }
        link = &p->all_next;
    }
}

static void wake_sleepers(uint64_t now) {
    for (process_t* p = all_procs; p; p = p->all_next) {
        if (p->state != TASK_SLEEPING || now < p->wake_ms) continue;
        p->win_sleep_ms += now - p->sleep_start_ms;
        p->state = TASK_READY;
        enqueue_wake(p);
    }
}

// --- Hail Mary planning (boot CPU, sched_lock held) ------------------------

static void replan(uint64_t now) {
    static hm_task_t tasks[SCHED_MAX_CPUS];
    static process_t* procs[SCHED_MAX_CPUS];
    uint64_t pool = program_pool();
    int periodic = now - last_plan_ms >= PLAN_PERIOD_MS;

    // Bring every core's time up to now: a core with its own program may
    // not have ticked for a while (SMP_SLOW_MS)
    for (int i = 0; i < cpu_count; i++) {
        if (cpus[i].online) charge_running(&cpus[i], 0);
    }

    // Core busy % since the last periodic plan
    if (periodic) {
        uint64_t window = now - last_plan_ms;
        for (int i = 0; i < cpu_count; i++) {
            uint64_t busy = cpus[i].busy_ms - cpus[i].busy_ms_mark;
            cpus[i].busy_ms_mark = cpus[i].busy_ms;
            cpus[i].load = window ? (uint32_t)(busy * 100 / window) : 0;
            if (cpus[i].load > 100) cpus[i].load = 100;
            uint64_t t = cpus[i].ticks;
            cpus[i].irq_rate = window ? (uint32_t)((t - cpus[i].ticks_mark) * 1000 / window) : 0;
            cpus[i].ticks_mark = t;
        }
        last_plan_ms = now;
    }

    int n = 0;
    for (process_t* p = all_procs; p; p = p->all_next) {
        if (p->state == TASK_DEAD) continue;
        // Measure what it wanted over its window: time alive minus time asleep
        uint64_t alive = now - p->win_start_ms;
        if (alive >= MIN_WINDOW_MS) {
            uint64_t slept = p->win_sleep_ms;
            if (p->state == TASK_SLEEPING) {
                slept += now - p->sleep_start_ms;
                p->sleep_start_ms = now;
            }
            p->demand = hailmary_smooth(p->demand, hailmary_sample(alive, slept));
            uint64_t used = p->win_run_ms * 100 / alive;
            p->usage = hailmary_smooth(p->usage, used > 100 ? 100 : (uint32_t)used);
            p->win_start_ms = now;
            p->win_run_ms = 0;
            p->win_sleep_ms = 0;
        }
        if (n < SCHED_MAX_CPUS) {
            procs[n] = p;
            tasks[n].demand = p->demand;
            tasks[n].heavy = p->heavy;
            tasks[n].dedicated = p->dedicated;
            tasks[n].mask = p->mask;
            n++;
        } else {
            p->mask = hm_state.spawn_mask;
        }
    }

    hailmary_plan(pool, tasks, n, &hm_state);

    int changed = 0;
    for (int i = 0; i < n; i++) {
        process_t* p = procs[i];
        if (p->mask != tasks[i].mask || p->dedicated != tasks[i].dedicated) {
            changed = 1;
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
    if (changed) kick_mask(pool);   // cores with slowed timers pick up the new plan
    plan_dirty = 0;
}

// --- Switching ----------------------------------------------------------------

static inline void fpu_save(process_t* p) {
    __asm__ volatile("fxsave64 (%0)" : : "r"(p->fpu) : "memory");
}

static inline void fpu_load(process_t* p) {
    __asm__ volatile("fxrstor64 (%0)" : : "r"(p->fpu) : "memory");
}

uint64_t schedule(uint64_t current_rsp, uint32_t tick_ms) {
    struct cpu* c = this_cpu();
    uint64_t now = sched_now_ms();
    uint64_t fl = spin_lock_irqsave(&sched_lock);

    process_t* cur = c->current;
    c->kicked = 0;
    charge_running(c, tick_ms);

    wake_sleepers(now);
    reap_dead();
    if (c->index == 0 && (plan_dirty || now - last_plan_ms >= PLAN_PERIOD_MS)) replan(now);

    if (cur) {
        if (cur->killed && cur->state != TASK_DEAD) {
            if (cur->state == TASK_READY) queue_remove(cur);
            cur->state = TASK_DEAD;
            plan_dirty = 1;
        }
        if (cur->state == TASK_RUNNING) {
            cur->state = TASK_READY;
            enqueue(cur);
        }
        // TASK_READY: woken while still here, already queued.
        // TASK_SLEEPING / TASK_DEAD: stays off the queue.
    }

    process_t* next = pick_next(c, cur);
    while (next && next->killed) {   // killed while waiting in the queue
        next->state = TASK_DEAD;
        plan_dirty = 1;
        if (next == cur) break;
        next = pick_next(c, cur);
    }
    if (next && next->state == TASK_DEAD) next = NULL;

    // Leaving a program that still wants to run (preempted, or moved off
    // this core by a new plan): wake the cores that may take it, since
    // theirs may have looked at the queue before it was back in it.
    if (cur && cur != next && cur->state == TASK_READY) {
        kick_mask(cur->mask ? cur->mask : program_pool());
    }

    if (next && next == cur) {
        cur->state = TASK_RUNNING;
        pick_timer(c, cur);
        spin_unlock_irqrestore(&sched_lock, fl);
        return current_rsp;
    }

    if (cur) {
        cur->rsp = current_rsp;
        fpu_save(cur);
        c->switch_from = &cur->on_cpu;   // cleared by the stub after the switch
    } else if (next) {
        c->idle_rsp = current_rsp;
    }

    if (next) {
        next->state = TASK_RUNNING;
        next->on_cpu = 1;
        next->cpu = c->index;
        c->current = next;
        c->current_pid = next->id;
        uint64_t top = (uint64_t)next->kernel_stack + KERNEL_STACK_SIZE;
        tss_set_rsp0(top);
        c->syscall_stack = top;
        fpu_load(next);
        __asm__ volatile("mov %0, %%cr3" : : "r"(next->cr3) : "memory");
        pick_timer(c, next);
        spin_unlock_irqrestore(&sched_lock, fl);
        return next->rsp;
    }

    // Nothing to run here: back to this core's idle loop
    c->current = NULL;
    c->current_pid = 0;
    pick_timer(c, NULL);
    if (!cur) {
        spin_unlock_irqrestore(&sched_lock, fl);
        return current_rsp;
    }
    __asm__ volatile("mov %0, %%cr3" : : "r"((uint64_t)kernel_pml4 - HHDM_OFFSET) : "memory");
    spin_unlock_irqrestore(&sched_lock, fl);
    return c->idle_rsp;
}

uint64_t sched_exit_current(uint64_t current_rsp) {
    struct cpu* c = this_cpu();
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    if (c->current) {
        c->current->state = TASK_DEAD;
        plan_dirty = 1;
    }
    spin_unlock_irqrestore(&sched_lock, fl);
    return schedule(current_rsp, 0);
}

void sched_exit(void) {
    process_t* p = this_cpu()->current;
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    if (p) p->state = TASK_DEAD;
    plan_dirty = 1;
    spin_unlock_irqrestore(&sched_lock, fl);
    // Switch away now, for good
    for (;;) __asm__ volatile("int %0" : : "i"(SCHED_YIELD_VECTOR));
}

void sched_sleep(uint32_t ms) {
    process_t* p = this_cpu()->current;
    if (!p) return;
    uint64_t now = sched_now_ms();
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    p->wake_ms = now + ms;
    p->sleep_start_ms = now;
    p->state = TASK_SLEEPING;
    spin_unlock_irqrestore(&sched_lock, fl);
    // Switch away right now instead of waiting for a tick. A core (maybe
    // another one) resumes us here once we are woken.
    while (__atomic_load_n(&p->state, __ATOMIC_ACQUIRE) == TASK_SLEEPING) {
        __asm__ volatile("int %0" : : "i"(SCHED_YIELD_VECTOR) : "memory");
    }
}

int sched_kill(int pid) {
    int found = 0;
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    for (process_t* p = all_procs; p; p = p->all_next) {
        if (p->id != pid || p->state == TASK_DEAD) continue;
        found = 1;
        p->killed = 1;
        if (p->on_cpu && p->cpu > 0) smp_kick(p->cpu);
        if (!p->on_cpu) {
            if (p->state == TASK_READY) queue_remove(p);
            if (p->state == TASK_READY || p->state == TASK_SLEEPING) p->state = TASK_DEAD;
        }
        plan_dirty = 1;
    }
    spin_unlock_irqrestore(&sched_lock, fl);
    return found;
}

int sched_snapshot(sched_info_t* out, int max) {
    int n = 0;
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    for (process_t* p = all_procs; p && n < max; p = p->all_next) {
        if (p->state == TASK_DEAD) continue;
        out[n].id = p->id;
        out[n].state = p->state;
        out[n].cpu = p->cpu;
        out[n].demand = p->demand;
        out[n].usage = p->usage;
        out[n].mask = p->mask;
        out[n].dedicated = p->dedicated;
        out[n].run_ms = p->run_ms;
        memcpy(out[n].name, p->name, sizeof(p->name));
        n++;
    }
    spin_unlock_irqrestore(&sched_lock, fl);
    // Oldest first
    for (int i = 0; i < n / 2; i++) {
        sched_info_t t = out[i]; out[i] = out[n - 1 - i]; out[n - 1 - i] = t;
    }
    return n;
}

int sched_task_count(void) {
    int n = 0;
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    for (process_t* p = all_procs; p; p = p->all_next) if (p->state != TASK_DEAD) n++;
    spin_unlock_irqrestore(&sched_lock, fl);
    return n;
}

void sched_plan_info(uint64_t* shared_mask, uint64_t* spawn_mask) {
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    *shared_mask = hm_state.shared_mask;
    *spawn_mask = hm_state.spawn_mask ? hm_state.spawn_mask : program_pool();
    spin_unlock_irqrestore(&sched_lock, fl);
}

uint64_t create_process_pml4() {
    void* page = pmm_alloc_page();
    if (!page) return 0;
    
    uint64_t* new_pml4 = (uint64_t*)((uint64_t)page + HHDM_OFFSET);
    
    // Clear user space entries (0 - 255)
    memset(new_pml4, 0, 256 * sizeof(uint64_t));
    
    // Copy kernel space entries (256 - 511) from kernel_pml4
    memcpy(&new_pml4[256], &kernel_pml4[256], 256 * sizeof(uint64_t));
    
    return (uint64_t)page; // Return physical address
}
