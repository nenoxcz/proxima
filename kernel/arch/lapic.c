// Local APIC driver: enable, EOI, IPIs for SMP start-up, and the timer.
// Uses x2APIC (registers through MSRs, one write per IPI, no busy wait)
// when the CPU has it, and the memory-mapped xAPIC page otherwise.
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
int lapic_x2;   // 1: x2APIC mode on every core

static inline uint32_t rd(uint32_t reg) {
    if (lapic_x2) return (uint32_t)rdmsr(0x800 + reg / 16);
    return lapic[reg / 4];
}
static inline void wr(uint32_t reg, uint32_t val) {
    if (lapic_x2) wrmsr(0x800 + reg / 16, val);
    else lapic[reg / 4] = val;
}

// One 64-bit ICR write in x2APIC; two writes and a busy bit in xAPIC
static void icr_wait(void);
static void icr_send(uint32_t apic_id, uint32_t low) {
    if (lapic_x2) {
        wrmsr(0x830, ((uint64_t)apic_id << 32) | low);
        return;
    }
    wr(LAPIC_ICR_HIGH, apic_id << 24);
    wr(LAPIC_ICR_LOW, low);
}

void lapic_map(uint64_t phys) {
    if (cpu_has(CPUF_X2APIC)) lapic_x2 = 1;   // QEMU: -cpu max,-x2apic to compare
    vmm_map_page(kernel_pml4, LAPIC_VIRT, phys & ~0xFFFULL, PTE_PRESENT | PTE_WRITE | PTE_PCD | PTE_PWT);
    __asm__ volatile("invlpg (%0)" : : "r"(LAPIC_VIRT) : "memory");
    lapic = (volatile uint32_t*)LAPIC_VIRT;
}

void lapic_enable(void) {
    uint64_t base = rdmsr(0x1B);
    if (!(base & (1ULL << 11))) { base |= 1ULL << 11; wrmsr(0x1B, base); } // APIC global enable
    if (lapic_x2 && !(base & (1ULL << 10))) wrmsr(0x1B, base | (1ULL << 10)); // then x2APIC
    wr(LAPIC_TPR, 0);
    wr(LAPIC_SVR, 0x100 | LAPIC_SPURIOUS_VECTOR);
}

uint32_t lapic_id(void) {
    if (lapic_x2) return (uint32_t)rdmsr(0x802);
    return rd(LAPIC_ID) >> 24;
}

void lapic_eoi(void) {
    wr(LAPIC_EOI, 0);
}

static void icr_wait(void) {
    if (lapic_x2) return;   // x2APIC has no delivery-status bit to wait on
    while (rd(LAPIC_ICR_LOW) & (1 << 12)) __asm__ volatile("pause");
}

void lapic_send_init(uint32_t apic_id) {
    icr_send(apic_id, 0x00004500); // INIT, level assert
    icr_wait();
}

void lapic_send_startup(uint32_t apic_id, uint8_t vector_page) {
    icr_send(apic_id, 0x00004600 | vector_page); // STARTUP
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

// TSC-deadline mode: the timer fires when the TSC reaches the value written
// to IA32_TSC_DEADLINE (0x6E0). One MSR write per arm, no conversion.
void lapic_timer_deadline_mode(void) {
    wr(LAPIC_LVT_TIMER, LAPIC_TIMER_VECTOR | (2 << 17));
    __asm__ volatile("mfence" ::: "memory");   // SDM: order the LVT write before 0x6E0
}

void lapic_timer_deadline(uint64_t tsc) { wrmsr(0x6E0, tsc); }   // 0 disarms

// Arms the timer one way (TSC deadline or one-shot count) with interrupts
// off and checks that its interrupt turns up as pending within about 1 ms.
// Used once at boot so a timer mode that does not work is never used.
// The interrupt stays pending and runs as one ordinary tick later.
int lapic_timer_selftest(int deadline, uint64_t tsc_per_ms) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t now = ((uint64_t)hi << 32) | lo;
    if (deadline) {
        lapic_timer_deadline_mode();
        lapic_timer_deadline(now + tsc_per_ms / 20);   // 50 us
    } else {
        lapic_timer_oneshot(64);
    }
    uint32_t irr_reg = 0x200 + 0x10 * (LAPIC_TIMER_VECTOR / 32);
    uint32_t bit = 1u << (LAPIC_TIMER_VECTOR % 32);
    int ok = 0;
    for (;;) {
        if (rd(irr_reg) & bit) { ok = 1; break; }
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        if ((((uint64_t)hi << 32) | lo) - now > tsc_per_ms * 2) break;
        __asm__ volatile("pause");
    }
    if (deadline) lapic_timer_deadline(0);
    lapic_timer_stop();
    return ok;
}

void lapic_timer_stop(void) {
    wr(LAPIC_LVT_TIMER, LAPIC_TIMER_VECTOR | (1 << 16)); // masked
    wr(LAPIC_TIMER_INIT, 0);
}

void lapic_send_ipi(uint32_t apic_id, uint8_t vector) {
    icr_wait();
    icr_send(apic_id, vector);      // fixed delivery, physical destination
}
