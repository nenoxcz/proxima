#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "gdt.h"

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

static struct gdt_entry gdt[7];
static struct gdt_ptr gp;
static struct tss_entry tss;
static uint8_t tss_kernel_stack[16384];

void gdt_set_gate(int num, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    gdt[num].base_low = (base & 0xFFFF);
    gdt[num].base_middle = (base >> 16) & 0xFF;
    gdt[num].base_high = (base >> 24) & 0xFF;
    gdt[num].limit_low = (limit & 0xFFFF);
    gdt[num].granularity = ((limit >> 16) & 0x0F) | (gran & 0xF0);
    gdt[num].access = access;
}

// Load the GDT and reload the segment registers on this CPU (no TSS)
void gdt_load(void) {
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
        : "r"(&gp)
        : "rax", "memory"
    );
}

void gdt_init() {
    gp.limit = (sizeof(struct gdt_entry) * 7) - 1;
    gp.base = (uint64_t)&gdt;
    
    gdt_set_gate(0, 0, 0, 0, 0);                // Null
    gdt_set_gate(1, 0, 0xFFFFFFFF, 0x9A, 0xAF); // Kernel Code
    gdt_set_gate(2, 0, 0xFFFFFFFF, 0x92, 0xCF); // Kernel Data
    gdt_set_gate(3, 0, 0xFFFFFFFF, 0xF2, 0xCF); // User Data
    gdt_set_gate(4, 0, 0xFFFFFFFF, 0xFA, 0xAF); // User Code
    
    // Initialize TSS
    uint8_t* tss_ptr = (uint8_t*)&tss;
    for (size_t i = 0; i < sizeof(struct tss_entry); i++) {
        tss_ptr[i] = 0;
    }
    
    tss.rsp0 = (uint64_t)&tss_kernel_stack[16384];
    tss.iomap_base = sizeof(struct tss_entry);
    
    uint64_t tss_base = (uint64_t)&tss;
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
    
    gdt_load();
    
    // Load Task Register (0x28 is selector for GDT entry 5)
    __asm__ volatile("ltr %%ax" : : "a"((uint16_t)0x28));
    
    write_serial("[GDT Dump]\n");
    uint64_t* gdt_raw = (uint64_t*)&gdt;
    for (int i = 0; i < 7; i++) {
        write_serial(" GDT["); write_serial_hex(i); write_serial("]: ");
        write_serial_hex(gdt_raw[i]);
        write_serial("\n");
    }
    
    write_serial("[GDT] Segment selectors and TSS reloaded successfully.\n");
}


// Kernel stack used when the CPU enters ring 0 from ring 3
void tss_set_rsp0(uint64_t rsp0) {
    tss.rsp0 = rsp0;
}
