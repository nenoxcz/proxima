#ifndef PROXIMA_SMP_H
#define PROXIMA_SMP_H
#include <stdint.h>

#define SMP_MAX_CPUS 64
#define SMP_TIMER_HZ 100

struct process;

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
    uint64_t busy_ms;              // time spent running programs
    uint64_t busy_ms_mark;         // busy_ms at the last plan
    uint32_t load;                 // % busy over the last plan window
    uint64_t ticks_mark;           // ticks at the last plan
    uint32_t irq_rate;             // timer interrupts per second over the last plan window
    uint64_t acct_tsc;             // TSC when this core last charged time to a program
    uint32_t acct_rem_us;          // leftover microseconds not yet charged
    uint8_t timer_mode;            // SMP_TIMER_FAST / SLOW / OFF (APs only)
    volatile uint8_t kicked;       // a wake-up IPI is on its way
};

// Sleep Hop: an AP's LAPIC timer only ticks as often as it has to.
//   FAST  10 ms   more than one program wants this core
//   SLOW  250 ms  one program has the core to itself (Hail Mary own core)
//   OFF           nothing to run; the core sleeps until an IPI wakes it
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
void smp_set_timer_mode(struct cpu* c, int mode); // call on that CPU
uint32_t smp_timer_period_ms(struct cpu* c);
void smp_kick(int cpu);        // wake-up IPI: makes that CPU run the scheduler
extern uint64_t tsc_per_ms;    // TSC ticks per millisecond, 0 if unknown

#endif
