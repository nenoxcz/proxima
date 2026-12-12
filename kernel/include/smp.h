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
};

#define CPU_OFF_SYSCALL_STACK 8
#define CPU_OFF_USER_RSP      16
#define CPU_OFF_SWITCH_FROM   24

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

#endif
