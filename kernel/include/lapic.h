#ifndef PROXIMA_LAPIC_H
#define PROXIMA_LAPIC_H
#include <stdint.h>

#define LAPIC_TIMER_VECTOR    0xF0
#define LAPIC_RESCHED_VECTOR  0xF1  // IPI: run the scheduler on this core
#define SCHED_YIELD_VECTOR    0xF2  // int from kernel code: switch away now
#define LAPIC_SPURIOUS_VECTOR 0xFF

// Local APIC (arch/lapic.c)
extern int lapic_x2;            // x2APIC mode is on
void lapic_map(uint64_t phys);        // map the MMIO page uncached; call once on the BSP
void lapic_enable(void);              // software-enable this CPU's LAPIC
uint32_t lapic_id(void);
void lapic_eoi(void);
void lapic_send_init(uint32_t apic_id);
void lapic_send_startup(uint32_t apic_id, uint8_t vector_page);
uint32_t lapic_calibrate_timer(void); // LAPIC timer counts per 10 ms (divide 16)
void lapic_timer_start(uint32_t count_per_tick); // periodic, LAPIC_TIMER_VECTOR
void lapic_timer_oneshot(uint32_t count);
void lapic_timer_stop(void);
int lapic_timer_selftest(int deadline, uint64_t tsc_per_ms); // 1 if its interrupt arrived
void lapic_timer_deadline_mode(void);     // switch this core to TSC-deadline mode
void lapic_timer_deadline(uint64_t tsc);  // fire at this TSC value, 0 = disarm
void lapic_send_ipi(uint32_t apic_id, uint8_t vector);

// Busy-wait using PIT channel 2. Does not need interrupts.
void pit_delay_us(uint32_t us);

#endif
