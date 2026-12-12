#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "gdt.h"
#include "smp.h"

struct gdt_entry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_middle;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
} __attribute__((packed));

struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

struct tss_descriptor {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_middle;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
    uint32_t base_upper32;
    uint32_t reserved;
} __attribute__((packed));

struct tss_entry {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

// One GDT and TSS per CPU: a TSS is marked busy once loaded, and each CPU
// needs its own ring-0 stack pointer (rsp0) for the program it runs.
static struct gdt_entry gdts[SMP_MAX_CPUS][7];
static struct gdt_ptr gps[SMP_MAX_CPUS];
static struct tss_entry tsss[SMP_MAX_CPUS];
static uint8_t tss_kernel_stack[16384]; // boot CPU's rsp0 before any program runs

static struct gdt_entry* gdt = gdts[0];

void gdt_set_gate(int num, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    gdt[num].base_low = (base & 0xFFFF);
    gdt[num].base_middle = (base >> 16) & 0xFF;
    gdt[num].base_high = (base >> 24) & 0xFF;
    gdt[num].limit_low = (limit & 0xFFFF);
    gdt[num].granularity = ((limit >> 16) & 0x0F) | (gran & 0xF0);
    gdt[num].access = access;
}

// Load a GDT and reload the segment registers (this resets the GS base)
static void gdt_load_ptr(struct gdt_ptr* gp) {
    __asm__ volatile(
        "lgdt (%0)\n\t"
        "push $0x08\n\t"
        "lea 1f(%%rip), %%rax\n\t"
        "push %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        "mov $0x10, %%ax\n\t"
        "mov %%ax, %%ds\n\t"
        "mov %%ax, %%es\n\t"
        "mov %%ax, %%fs\n\t"
        "mov %%ax, %%gs\n\t"
        "mov %%ax, %%ss\n\t"
        :
        : "r"(gp)
        : "rax", "memory"
    );
}

void gdt_load(void) { gdt_load_ptr(&gps[0]); }

// Build CPU idx's GDT and TSS, load them and the task register
void gdt_init_cpu(int idx, uint64_t rsp0) {
    gdt = gdts[idx];
    struct gdt_ptr* gp = &gps[idx];
    struct tss_entry* t = &tsss[idx];
    gp->limit = (sizeof(struct gdt_entry) * 7) - 1;
    gp->base = (uint64_t)gdt;
    
    gdt_set_gate(0, 0, 0, 0, 0);                // Null
    gdt_set_gate(1, 0, 0xFFFFFFFF, 0x9A, 0xAF); // Kernel Code
    gdt_set_gate(2, 0, 0xFFFFFFFF, 0x92, 0xCF); // Kernel Data
    gdt_set_gate(3, 0, 0xFFFFFFFF, 0xF2, 0xCF); // User Data
    gdt_set_gate(4, 0, 0xFFFFFFFF, 0xFA, 0xAF); // User Code
    
    // Initialize TSS
    uint8_t* tss_ptr = (uint8_t*)t;
    for (size_t i = 0; i < sizeof(struct tss_entry); i++) {
        tss_ptr[i] = 0;
    }
    
    t->rsp0 = rsp0;
    t->iomap_base = sizeof(struct tss_entry);
    
    uint64_t tss_base = (uint64_t)t;
    uint32_t tss_limit = sizeof(struct tss_entry) - 1;
    
    struct tss_descriptor* desc = (struct tss_descriptor*)&gdt[5];
    desc->limit_low = (tss_limit & 0xFFFF);
    desc->base_low = (tss_base & 0xFFFF);
    desc->base_middle = (tss_base >> 16) & 0xFF;
    desc->access = 0x89; // Present, Ring 0, Type 9 (64-bit TSS)
    desc->granularity = ((tss_limit >> 16) & 0x0F);
    desc->base_high = (tss_base >> 24) & 0xFF;
    desc->base_upper32 = (tss_base >> 32) & 0xFFFFFFFF;
    desc->reserved = 0;
    
    gdt_load_ptr(gp);
    
    // Load Task Register (0x28 is selector for GDT entry 5)
    __asm__ volatile("ltr %%ax" : : "a"((uint16_t)0x28));
    gdt = gdts[0];
}

void gdt_init() {
    gdt_init_cpu(0, (uint64_t)&tss_kernel_stack[16384]);
    write_serial("[GDT] Segment selectors and TSS reloaded successfully.\n");
}

// Kernel stack used when this CPU enters ring 0 from ring 3
void tss_set_rsp0(uint64_t rsp0) {
    tsss[this_cpu()->index].rsp0 = rsp0;
}
