// Local APIC driver: enable, EOI, IPIs for SMP start-up, and the timer.
#include <stdint.h>
#include "lapic.h"
#include "mm.h"
#include "io.h"
#include "cpu.h"

#define LAPIC_VIRT 0xffff900020000000ULL

#define LAPIC_ID        0x020
#define LAPIC_TPR       0x080
#define LAPIC_EOI       0x0B0
#define LAPIC_SVR       0x0F0
#define LAPIC_ICR_LOW   0x300
#define LAPIC_ICR_HIGH  0x310
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_TIMER_INIT 0x380
#define LAPIC_TIMER_CUR  0x390
#define LAPIC_TIMER_DIV  0x3E0

#define PTE_PWT (1ULL << 3)
#define PTE_PCD (1ULL << 4)

static volatile uint32_t* lapic = 0;

static inline uint32_t rd(uint32_t reg) { return lapic[reg / 4]; }
static inline void wr(uint32_t reg, uint32_t val) { lapic[reg / 4] = val; }

void lapic_map(uint64_t phys) {
    vmm_map_page(kernel_pml4, LAPIC_VIRT, phys & ~0xFFFULL, PTE_PRESENT | PTE_WRITE | PTE_PCD | PTE_PWT);
    __asm__ volatile("invlpg (%0)" : : "r"(LAPIC_VIRT) : "memory");
    lapic = (volatile uint32_t*)LAPIC_VIRT;
}

void lapic_enable(void) {
    uint64_t base = rdmsr(0x1B);
    if (!(base & (1ULL << 11))) wrmsr(0x1B, base | (1ULL << 11)); // APIC global enable
    wr(LAPIC_TPR, 0);
    wr(LAPIC_SVR, 0x100 | LAPIC_SPURIOUS_VECTOR);
}

uint32_t lapic_id(void) {
    return rd(LAPIC_ID) >> 24;
}

void lapic_eoi(void) {
    wr(LAPIC_EOI, 0);
}

static void icr_wait(void) {
    while (rd(LAPIC_ICR_LOW) & (1 << 12)) __asm__ volatile("pause");
}

void lapic_send_init(uint32_t apic_id) {
    wr(LAPIC_ICR_HIGH, apic_id << 24);
    wr(LAPIC_ICR_LOW, 0x00004500); // INIT, level assert
    icr_wait();
}

void lapic_send_startup(uint32_t apic_id, uint8_t vector_page) {
    wr(LAPIC_ICR_HIGH, apic_id << 24);
    wr(LAPIC_ICR_LOW, 0x00004600 | vector_page); // STARTUP
    icr_wait();
}

// PIT channel 2, mode 0, gated through port 0x61. 1193182 Hz input clock.
static void pit_wait_ticks(uint16_t ticks) {
    uint8_t ctl = inb(0x61);
    outb(0x61, (ctl & 0xFD) | 0x01); // speaker off, gate on
    outb(0x43, 0xB0);                // channel 2, lo/hi, mode 0
    outb(0x42, ticks & 0xFF);
    outb(0x42, ticks >> 8);
    ctl = inb(0x61) & 0xFE;          // restart the count by toggling the gate
    outb(0x61, ctl);
    outb(0x61, ctl | 0x01);
    while (!(inb(0x61) & 0x20)) __asm__ volatile("pause");
}

void pit_delay_us(uint32_t us) {
    while (us > 0) {
        uint32_t chunk = us > 50000 ? 50000 : us;
        uint32_t ticks = (uint32_t)(((uint64_t)chunk * 1193182ULL) / 1000000ULL);
        if (ticks < 1) ticks = 1;
        pit_wait_ticks((uint16_t)ticks);
        us -= chunk;
    }
}

uint32_t lapic_calibrate_timer(void) {
    wr(LAPIC_TIMER_DIV, 0x3);              // divide by 16
    wr(LAPIC_LVT_TIMER, 1 << 16);          // masked while measuring
    wr(LAPIC_TIMER_INIT, 0xFFFFFFFF);
    pit_delay_us(10000);
    uint32_t elapsed = 0xFFFFFFFF - rd(LAPIC_TIMER_CUR);
    wr(LAPIC_TIMER_INIT, 0);
    return elapsed;
}

void lapic_timer_start(uint32_t count_per_tick) {
    wr(LAPIC_TIMER_DIV, 0x3);
    wr(LAPIC_LVT_TIMER, LAPIC_TIMER_VECTOR | (1 << 17)); // periodic
    wr(LAPIC_TIMER_INIT, count_per_tick);
}

void lapic_timer_oneshot(uint32_t count) {
    wr(LAPIC_TIMER_DIV, 0x3);
    wr(LAPIC_LVT_TIMER, LAPIC_TIMER_VECTOR);             // one-shot
    wr(LAPIC_TIMER_INIT, count);
}

void lapic_timer_stop(void) {
    wr(LAPIC_LVT_TIMER, LAPIC_TIMER_VECTOR | (1 << 16)); // masked
    wr(LAPIC_TIMER_INIT, 0);
}

void lapic_send_ipi(uint32_t apic_id, uint8_t vector) {
    icr_wait();
    wr(LAPIC_ICR_HIGH, apic_id << 24);
    wr(LAPIC_ICR_LOW, vector);      // fixed delivery, physical destination
}
