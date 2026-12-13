#ifndef PROXIMA_IDT_H
#define PROXIMA_IDT_H
#include <stdint.h>

// Register frame pushed by the ISR and syscall stubs
struct regs {
    uint64_t rax, rbx, rcx, rdx, rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t int_no, err_code;
    uint64_t rip, cs, rflags, rsp, ss;
};

// IDT, PIC and interrupt dispatch (arch/idt.c)
extern uint64_t timer_ticks;
void idt_set_gate(uint8_t num, uint64_t base, uint16_t sel, uint8_t flags);
void idt_init(void);
void idt_load(void);
uint64_t interrupt_handler(struct regs* r);
// Send PIC line `line` to handler (on core 0) and unmask it. handler returns
// 1 when it woke a program. 0 if the line can't be routed.
int idt_route_pic(int line, int (*handler)(void));

#endif
