#ifndef PROXIMA_SMP_H
#define PROXIMA_SMP_H
#include <stdint.h>

#define SMP_MAX_CPUS 64
#define SMP_TIMER_HZ 100

struct cpu {
    int index;                 // 0 = boot CPU
    uint32_t lapic_id;
    volatile int online;
    volatile uint64_t ticks;   // LAPIC timer ticks on this CPU
    void* stack;               // kernel stack (APs)
};

extern struct cpu cpus[SMP_MAX_CPUS];
extern int cpu_count;          // CPUs listed by ACPI
extern volatile int cpus_online;

// Bring up every CPU in the MADT. Call on the boot CPU with interrupts off,
// after the heap, GDT and IDT exist. Safe when ACPI is missing (stays 1 CPU).
struct limine_memmap_response;
void smp_set_memmap(struct limine_memmap_response* mm);
void smp_init(uint64_t rsdp_phys);
struct cpu* smp_this_cpu(void);
void smp_timer_tick(void);     // LAPIC timer interrupt
uint64_t smp_ap_mask(void);    // online CPUs except CPU 0, as a bit mask

#endif
