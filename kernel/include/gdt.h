#ifndef PROXIMA_GDT_H
#define PROXIMA_GDT_H
#include <stdint.h>

// GDT + TSS (arch/gdt.c)
void gdt_set_gate(int num, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran);
void gdt_init(void);
void gdt_load(void);
void gdt_init_cpu(int idx, uint64_t rsp0);
void tss_set_rsp0(uint64_t rsp0);

#endif
