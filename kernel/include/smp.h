#ifndef PROXIMA_SMP_H
#define PROXIMA_SMP_H
#include <stdint.h>

#define SMP_MAX_CPUS 64
#define SMP_TIMER_HZ 100

struct process;

#define SMP_PAGE_MAG     32   // free pages a core keeps for itself
#define SMP_ZERO_MAG     32   // pages an idle core has already zeroed
#define SMP_PAGE_BATCH   16   // pages moved to or from the shared pool at once
#define SMP_SVC_TLB    1u     // cpu.svc_req: flush the TLB
#define SMP_SVC_DRAIN  2u     // cpu.svc_req: give cached free pages back
#define SMP_SVC_CREW   4u     // cpu.svc_req: help encrypt (stage 61, fs/fcrypt.c)
extern void (*volatile smp_desk_hook)(void);   // stage 68: gui/desk.c
#define SMP_SVC_DESK   8u     // cpu.svc_req, core 0: keys the desktop typed (stage 68, gui/desk.c)
#define SMP_HEAP_CLASSES 10   // blocks of 32, 64, ... 16384 bytes (a kernel stack)
#define SMP_HEAP_KEEP    32   // freed blocks a core keeps per size class

// Per-CPU data. GS points at this CPU's entry while in the kernel (swapgs on
// every entry from and exit to ring 3), so the first fields have fixed
// offsets that the syscall and interrupt stubs use.
struct cpu {
    struct cpu* self;              // gs:0
    uint64_t syscall_stack;        // gs:8   kernel stack top for syscall entry
    uint64_t user_rsp;             // gs:16  scratch for the user RSP on syscall entry
    volatile uint32_t* switch_from;// gs:24  on_cpu flag cleared once the stack switch is done
    int index;                     // 0 = boot CPU
    uint32_t lapic_id;
    volatile int online;
    volatile uint64_t ticks;       // timer ticks on this CPU
    void* stack;                   // kernel stack (APs)
    struct process* current;       // program running here, NULL when idle
    volatile int current_pid;      // its PID, 0 when idle (for display)
    uint64_t idle_rsp;             // saved idle context while a program runs
    uint32_t load;                 // % busy over the last plan window (planner writes)
    uint64_t ticks_mark;           // ticks at the last plan (planner only)
    uint32_t irq_rate;             // timer interrupts per second over the last plan window
    uint64_t busy_tsc;             // TSC cycles spent running programs (this core writes)
    uint64_t busy_mark;            // busy estimate at the last plan (planner only)
    uint64_t acct_tsc;             // TSC when this core last charged time to a program
    uint8_t timer_mode;            // SMP_TIMER_FAST / SLOW / OFF, for display (APs only)
    volatile uint8_t kicked;       // a wake-up IPI is on its way
    volatile uint64_t idle_since;  // TSC when this core last ran out of work (idle poll)
    volatile uint8_t polling;      // in idle poll: a kick needs no IPI (smp_kick)
    uint64_t idle_poll_hits;       // wakes that found it still polling, not halted
    volatile uint8_t scan;         // someone asked this core to look over its programs
    volatile uint8_t wake_scan;    // a sleeper here was woken early (sched_wake)
    uint64_t timer_deadline;       // TSC when the armed one-shot timer fires, 0 = none
    uint8_t lvt_deadline;          // the LAPIC timer is in TSC-deadline mode

    // Local Hop: this core's own programs. Only this core touches these,
    // with interrupts off, so they need no lock.
    struct process* rq_head;       // ready to run here, in order
    struct process* rq_tail;
    struct process* sleepers;      // asleep here, soonest wake first

    // Cross Hop: other cores hand programs to this one by pushing them here
    // (lock-free), then kick it with an IPI. This core empties it in schedule.
    struct process* volatile inbox;

    // Per-core memory caches (mm/pmm.c, mm/heap.c). Only this core touches
    // them, with interrupts off, so most allocations take no lock.
    uint32_t page_mag_n;
    uint64_t page_mag[SMP_PAGE_MAG];   // free physical pages kept here
    void* heap_cache[SMP_HEAP_CLASSES];    // freed small blocks, per size class
    uint16_t heap_cache_n[SMP_HEAP_CLASSES];
    // Lazy FPU: whose SSE/x87 state is in this core's registers right now,
    // and whether CR0.TS is set (the next SSE instruction traps to load it)
    void* fpu_live;
    uint8_t ts_set;
    uint64_t fpu_traps;            // #NM traps taken: programs that used SSE
    // Idle Hop: pages this core zeroed while it had nothing else to do
    uint32_t zero_mag_n;
    uint64_t zero_mag[SMP_ZERO_MAG];
    uint64_t zero_hits, zero_misses;   // pmm_alloc_zeroed served from it or not
    // Lazy address space: the program whose page tables this idle core still
    // has loaded, so waking it again needs no CR3 reload (and no TLB flush).
    // The reaper never frees a program that a core still has loaded here.
    void* volatile lazy_mm;
    uint64_t cr3_kept;             // switches that skipped the CR3 reload
    // Page tables loaded on this core right now (a program's, or 0 / the
    // kernel's). A core that unmaps a program's memory asks every core with
    // the same tables loaded to flush its TLB and waits for the answer.
    volatile uint64_t live_cr3;
    // Requests from other cores, served in smp_tlb_service: SMP_SVC_TLB
    // (that flush), SMP_SVC_DRAIN (hand cached free pages back, mm/pmm.c)
    volatile uint32_t svc_req;
    uint64_t tlb_flushes;          // flushes done for other cores
    uint64_t fs_live;              // FS base in this core's MSR (thread pointer)
} __attribute__((aligned(64)));   // each core's block starts its own cache line

// Sleep Hop: an AP's LAPIC timer fires once, only when it has to:
//   FAST  10 ms   more than one program wants this core
//   SLOW  250 ms  one program has the core to itself (Hail Mary own core)
//   OFF           nothing to run; the core sleeps until an IPI wakes it
// and in every mode no later than the moment its next sleeper is due.
#define SMP_TIMER_FAST 0
#define SMP_TIMER_SLOW 1
#define SMP_TIMER_OFF  2
#define SMP_SLOW_MS    250

#define CPU_OFF_SYSCALL_STACK 8
#define CPU_OFF_USER_RSP      16
#define CPU_OFF_SWITCH_FROM   24
#define CPU_OFF_INDEX         32
#define CPU_OFF_CURRENT_PID   72

static inline struct cpu* this_cpu(void) {
    struct cpu* c;
    __asm__ volatile("movq %%gs:0, %0" : "=r"(c));
    return c;
}

extern struct cpu cpus[SMP_MAX_CPUS];
extern int cpu_count;          // CPUs listed by ACPI
extern volatile int cpus_online;
extern volatile int smp_percpu_ready; // GS points at this CPU's entry

// Bring up every CPU in the MADT. Call on the boot CPU with interrupts off,
// after the heap, GDT and IDT exist. Safe when ACPI is missing (stays 1 CPU).
// Point GS at CPU 0's entry. Call on the boot CPU right after gdt_init.
void smp_early_init(void);

struct limine_memmap_response;
void smp_set_memmap(struct limine_memmap_response* mm);
void smp_init(uint64_t rsdp_phys);
struct cpu* smp_this_cpu(void);
void smp_timer_tick(void);     // LAPIC timer interrupt
uint64_t smp_ap_mask(void);    // online CPUs except CPU 0, as a bit mask
void smp_timer_oneshot(uint64_t tsc_from_now);    // arm this CPU's timer; 0 stops it
uint32_t smp_timer_period_ms(struct cpu* c);
void smp_kick(int cpu);        // wake-up IPI: makes that CPU run the scheduler
// Flush the TLB on every core that has the page tables at cr3 loaded, this
// one included, and wait until they all have. Interrupts may be off.
void smp_tlb_shootdown(uint64_t cr3);
// Answer a pending flush request; call it wherever this core spins with
// interrupts off on something another core may hold while it waits on us.
void smp_tlb_service(void);
extern uint64_t tsc_per_ms;    // TSC ticks per millisecond, 0 if unknown
// Uptime from the TSC: ms = high 64 bits of (rdtsc - tsc_boot) * tsc_ms_mult.
// Both stay 0 until the TSC is calibrated (the PIT count is used until then).
extern uint64_t tsc_boot, tsc_ms_mult, tsc_ns_mult;
// Read-only page every program sees at TIME_PAGE_VIRT:
// [0] tsc_boot, [1] tsc_ms_mult, [2] tsc_per_ms (0 until calibrated),
// [3] tsc_ns_mult: ns since boot = (rdtsc - tsc_boot) * [3] >> 32 (128-bit),
// [4] real time at boot in ns since 1970 (0 until first asked for)
#define TIME_PAGE_VIRT 0x00007FFF00000000ULL   // high, out of the way of program images
extern uint64_t time_page_phys;

#endif
