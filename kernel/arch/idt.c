#include <stdint.h>
#include "io.h"
#include "serial.h"
#include "idt.h"
#include "mouse.h"
#include "keyboard.h"
#include "gui.h"
#include "sched.h"
#include "lapic.h"
#include "net.h"
#include "smp.h"
#include "uvm.h"
#include "terminal.h"
#include "harden.h"
void wnd_raw_key(uint8_t sc);

// --- IDT (Interrupt Descriptor Table) & PIC ---
struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  attributes;
    uint16_t offset_middle;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

struct idt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct idt_entry idt[256];
static struct idt_ptr ip;

void idt_set_gate(uint8_t num, uint64_t base, uint16_t sel, uint8_t flags) {
    idt[num].offset_low = (base & 0xFFFF);
    idt[num].offset_middle = (base >> 16) & 0xFFFF;
    idt[num].offset_high = (base >> 32) & 0xFFFFFFFF;
    idt[num].selector = sel;
    idt[num].ist = 0;
    idt[num].attributes = flags;
    idt[num].reserved = 0;
}


uint64_t timer_ticks __attribute__((aligned(64))) = 0;   // own cache line: every core reads it
static int (*pic_handler[16])(void);   // device lines, see idt_route_pic
static int (*pic_handler2[16])(void);  // a second device on the same line

uint64_t interrupt_handler(struct regs* r) {
    if (r->int_no == 44) {
        uint8_t status = inb(0x64);
        if ((status & 0x20) == 0x20) {
            uint8_t mouse_data = inb(0x60);
            mouse_handler_byte(mouse_data);
        }
        outb(0xA0, 0x20); // Slave PIC EOI
        outb(0x20, 0x20); // Master PIC EOI
        return (uint64_t)r;
    }
    
    if (r->int_no == LAPIC_TIMER_VECTOR) {
        smp_timer_tick();
        lapic_eoi();
        return schedule((uint64_t)r, smp_timer_period_ms(this_cpu()));
    }

    if (r->int_no == LAPIC_RESCHED_VECTOR) {   // another core woke us
        smp_tlb_service();                     // or asked for a TLB flush
        this_cpu()->ticks++;                   // counted with timer ticks in irq/s
        lapic_eoi();
        return schedule((uint64_t)r, 0);
    }

    if (r->int_no == SCHED_YIELD_VECTOR) {     // kernel code gave up the core
        return schedule((uint64_t)r, 0);
    }

    if (r->int_no == LAPIC_SPURIOUS_VECTOR) {
        return (uint64_t)r; // spurious: no EOI
    }

    if (r->int_no == 33) {
        uint8_t status = inb(0x64);
        if ((status & 0x01) && !(status & 0x20)) {
            uint8_t sc = inb(0x60);
            wnd_raw_key(sc);    // stage 73: key down and up, for programs' windows (sched/wnd.c)
            keyboard_handler_byte(sc);
        }
        outb(0x20, 0x20); // Master PIC EOI
        return (uint64_t)r;
    }

    if (r->int_no == 32) {
        timer_ticks++;
        this_cpu()->ticks++;
        outb(0x20, 0x20); // Master PIC EOI
        
        terminal_drain();   // text programs wrote from any core
        net_tick();         // frames that came in, retries, the shell's pings
        if (timer_ticks % 18 == 0) {
            graphics_compose();
        }
        
        return schedule((uint64_t)r, PIT_TICK_MS);
    }
    
    if (r->int_no > 32 && r->int_no < 48 && pic_handler[r->int_no - 32]) {
        int woke = pic_handler[r->int_no - 32]();
        if (pic_handler2[r->int_no - 32]) woke |= pic_handler2[r->int_no - 32]();
        if (r->int_no >= 40) outb(0xA0, 0x20);   // slave PIC EOI
        outb(0x20, 0x20);                          // master PIC EOI
        return woke ? schedule((uint64_t)r, 0) : (uint64_t)r;
    }

    if (r->int_no == 7) {          // #NM: lazy FPU, load this program's state
        sched_fpu_trap();
        return (uint64_t)r;
    }

    // Lazy Hop: first touch of reserved program memory, from the program
    // or from a system call copying into it
    if (r->int_no == 14 && this_cpu()->current) {
        uint64_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        if (uvm_fault(cr2, (r->err_code & 2) != 0, (r->err_code & 0x10) != 0)) return (uint64_t)r;
    }

    // Exception Handler
    if (r->int_no < 32 && (r->cs & 3)) {
        // A user program faulted: stop just that program
        write_serial("[INT] User program fault, vector "); write_serial_hex(r->int_no);
        write_serial(" at RIP "); write_serial_hex(r->rip); write_serial("\n");
        return sched_exit_current((uint64_t)r);
    }
    if (r->int_no == 14 && this_cpu()->current) {
        // A system call touched program memory that another thread of the
        // same program unmapped after the call checked it. The program
        // broke its own rules: stop it, not the machine. (Calls that copy
        // program memory hold no lock while they copy.)
        uint64_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        if (cr2 < 0x0000800000000000ULL && (r->err_code & 1)) {
            // The page is there: the kernel touched it without opening the
            // window (SMAP) or wrote a read-only page (WP). Stop the program.
            harden_report_fault(cr2, r->err_code, r->rip);
            process_t* g = proc_group(this_cpu()->current);
            if (uvm_lock_mine(g)) uvm_unlock(g);
            return sched_exit_current((uint64_t)r);
        }
        if (cr2 < 0x0000800000000000ULL) {
            write_serial("[INT] System call hit unmapped program memory at ");
            write_serial_hex(cr2); write_serial("\n");
            process_t* g = proc_group(this_cpu()->current);
            if (uvm_lock_mine(g)) uvm_unlock(g);   // the call held it
            return sched_exit_current((uint64_t)r);
        }
    }
    if (r->int_no < 32) {
        write_serial("[INT] Exception occurred. System halted.\n");
        write_serial("CPU:    "); write_serial_hex((uint64_t)this_cpu()->index); write_serial("\n");
        write_serial("Vector: "); write_serial_hex(r->int_no); write_serial("\n");
        write_serial("RIP:    "); write_serial_hex(r->rip);    write_serial("\n");
        write_serial("CS:     "); write_serial_hex(r->cs);     write_serial("\n");
        write_serial("RSP:    "); write_serial_hex(r->rsp);    write_serial("\n");
        write_serial("RFLAGS: "); write_serial_hex(r->rflags); write_serial("\n");
        write_serial("RAX:    "); write_serial_hex(r->rax);    write_serial("\n");
        write_serial("RBX:    "); write_serial_hex(r->rbx);    write_serial("\n");
        write_serial("RCX:    "); write_serial_hex(r->rcx);    write_serial("\n");
        write_serial("RDX:    "); write_serial_hex(r->rdx);    write_serial("\n");
        write_serial("RBP:    "); write_serial_hex(r->rbp);    write_serial("\n");
        write_serial("RSI:    "); write_serial_hex(r->rsi);    write_serial("\n");
        write_serial("RDI:    "); write_serial_hex(r->rdi);    write_serial("\n");
        write_serial("ERR:    "); write_serial_hex(r->err_code); write_serial("\n");
        for (;;) {
            __asm__ volatile("hlt");
        }
    }
    return (uint64_t)r;
}

// ISR Assembly Hooks (Vector definitions mapped to common handler stub)
__asm__(
    ".global isr0\n\t"
    "isr0:\n\t"
    "pushq $0\n\t"
    "pushq $0\n\t"
    "jmp isr_common_stub\n\t"
    
    ".global isr7\n\t"
    "isr7:\n\t"
    "pushq $0\n\t"
    "pushq $7\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr8\n\t"
    "isr8:\n\t"
    "pushq $8\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr13\n\t"
    "isr13:\n\t"
    "pushq $13\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr14\n\t"
    "isr14:\n\t"
    "pushq $14\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr32\n\t"
    "isr32:\n\t"
    "pushq $0\n\t"
    "pushq $32\n\t"
    "jmp isr_common_stub\n\t"
    
    ".global isr33\n\t"
    "isr33:\n\t"
    "pushq $0\n\t"
    "pushq $33\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr44\n\t"
    "isr44:\n\t"
    "pushq $0\n\t"
    "pushq $44\n\t"
    "jmp isr_common_stub\n\t"
    
    ".global isr_pic3\n\t"
    "isr_pic3:\n\t"
    "pushq $0\n\t"
    "pushq $35\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic4\n\t"
    "isr_pic4:\n\t"
    "pushq $0\n\t"
    "pushq $36\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic5\n\t"
    "isr_pic5:\n\t"
    "pushq $0\n\t"
    "pushq $37\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic6\n\t"
    "isr_pic6:\n\t"
    "pushq $0\n\t"
    "pushq $38\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic7\n\t"
    "isr_pic7:\n\t"
    "pushq $0\n\t"
    "pushq $39\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic9\n\t"
    "isr_pic9:\n\t"
    "pushq $0\n\t"
    "pushq $41\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic10\n\t"
    "isr_pic10:\n\t"
    "pushq $0\n\t"
    "pushq $42\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic11\n\t"
    "isr_pic11:\n\t"
    "pushq $0\n\t"
    "pushq $43\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic13\n\t"
    "isr_pic13:\n\t"
    "pushq $0\n\t"
    "pushq $45\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic14\n\t"
    "isr_pic14:\n\t"
    "pushq $0\n\t"
    "pushq $46\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr_pic15\n\t"
    "isr_pic15:\n\t"
    "pushq $0\n\t"
    "pushq $47\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr240\n\t"
    "isr240:\n\t"
    "pushq $0\n\t"
    "pushq $240\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr241\n\t"
    "isr241:\n\t"
    "pushq $0\n\t"
    "pushq $241\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr242\n\t"
    "isr242:\n\t"
    "pushq $0\n\t"
    "pushq $242\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr255\n\t"
    "isr255:\n\t"
    "pushq $0\n\t"
    "pushq $255\n\t"
    "jmp isr_common_stub\n\t"

    "isr_common_stub:\n\t"
    HARDEN_CLAC_ASM                        // program memory closed in every handler
    // Coming from ring 3: switch GS to this CPU's data (CS is at 24 here)
    "testb $3, 24(%rsp)\n\t"
    "jz 1f\n\t"
    "swapgs\n\t"
    "1:\n\t"
    "pushq %r15; pushq %r14; pushq %r13; pushq %r12\n\t"
    "pushq %r11; pushq %r10; pushq %r9; pushq %r8\n\t"
    "pushq %rdi; pushq %rsi; pushq %rbp; pushq %rdx\n\t"
    "pushq %rcx; pushq %rbx; pushq %rax\n\t"
    "movq %rsp, %rdi\n\t"
    "call interrupt_handler\n\t"
    "movq %rax, %rsp\n\t"
    // Now off the old program's stack: let other CPUs pick it up
    "movq %gs:24, %rax\n\t"
    "testq %rax, %rax\n\t"
    "jz 2f\n\t"
    "movl $0, (%rax)\n\t"
    "movq $0, %gs:24\n\t"
    "2:\n\t"
    "popq %rax; popq %rbx; popq %rcx; popq %rdx\n\t"
    "popq %rbp; popq %rsi; popq %rdi; popq %r8\n\t"
    "popq %r9; popq %r10; popq %r11; popq %r12\n\t"
    "popq %r13; popq %r14; popq %r15\n\t"
    "addq $16, %rsp\n\t"
    // Going back to ring 3: give GS back to the user (CS is at 8 here)
    "testb $3, 8(%rsp)\n\t"
    "jz 3f\n\t"
    "swapgs\n\t"
    "3:\n\t"
    "iretq\n\t"
);

extern void isr0();
extern void isr7();
extern void isr8();
extern void isr13();
extern void isr14();
extern void isr32();
extern void isr33();
extern void isr240();
extern void isr241();
extern void isr242();
extern void isr255();
extern void isr44();
extern void isr_pic3();
extern void isr_pic4();
extern void isr_pic5();
extern void isr_pic6();
extern void isr_pic7();
extern void isr_pic9();
extern void isr_pic10();
extern void isr_pic11();
extern void isr_pic13();
extern void isr_pic14();
extern void isr_pic15();

// Device lines on the PIC (3-15 but 8 and 12): a handler per line
// (pic_handler, above). It returns 1 when it woke a program, so the
// scheduler should look.
static void (*const pic_stub[16])(void) = {
    [3] = isr_pic3,
    [4] = isr_pic4,
    [5] = isr_pic5,
    [6] = isr_pic6,
    [7] = isr_pic7,
    [9] = isr_pic9,
    [10] = isr_pic10,
    [11] = isr_pic11,
    [13] = isr_pic13,
    [14] = isr_pic14,
    [15] = isr_pic15,
};

int idt_route_pic(int line, int (*handler)(void)) {
    if (line < 0 || line > 15 || !pic_stub[line]) return 0;
    if (pic_handler[line] && pic_handler[line] != handler) {
        if (pic_handler2[line] && pic_handler2[line] != handler) return 0;
        pic_handler2[line] = handler;          // shared line: both look
        return 1;
    }
    pic_handler[line] = handler;
    idt_set_gate((uint8_t)(32 + line), (uint64_t)pic_stub[line], 0x08, 0x8E);
    if (line < 8) outb(0x21, inb(0x21) & (uint8_t)~(1u << line));
    else outb(0xA1, inb(0xA1) & (uint8_t)~(1u << (line - 8)));
    return 1;
}

// Load the IDT on this CPU (APs share the BSP's table)
void idt_load(void) {
    __asm__ volatile("lidt (%0)" : : "r"(&ip));
}

void idt_init() {
    ip.limit = (sizeof(struct idt_entry) * 256) - 1;
    ip.base = (uint64_t)&idt;
    
    for (int i = 0; i < 256; i++) {
        idt_set_gate(i, 0, 0, 0);
    }
    
    idt_set_gate(0, (uint64_t)isr0, 0x08, 0x8E);
    idt_set_gate(7, (uint64_t)isr7, 0x08, 0x8E);
    idt_set_gate(8, (uint64_t)isr8, 0x08, 0x8E);
    idt_set_gate(13, (uint64_t)isr13, 0x08, 0x8E);
    idt_set_gate(14, (uint64_t)isr14, 0x08, 0x8E);
    idt_set_gate(32, (uint64_t)isr32, 0x08, 0x8E);
    idt_set_gate(33, (uint64_t)isr33, 0x08, 0x8E);
    idt_set_gate(LAPIC_TIMER_VECTOR, (uint64_t)isr240, 0x08, 0x8E);
    idt_set_gate(LAPIC_RESCHED_VECTOR, (uint64_t)isr241, 0x08, 0x8E);
    idt_set_gate(SCHED_YIELD_VECTOR, (uint64_t)isr242, 0x08, 0x8E);
    idt_set_gate(LAPIC_SPURIOUS_VECTOR, (uint64_t)isr255, 0x08, 0x8E);
    idt_set_gate(44, (uint64_t)isr44, 0x08, 0x8E);
    
    // Remap PIC offsets
    outb(0x20, 0x11);
    outb(0xA0, 0x11);
    outb(0x21, 0x20); // Master vector 32 (IRQ 0-7)
    outb(0xA1, 0x28); // Slave vector 40 (IRQ 8-15)
    outb(0x21, 0x04);
    outb(0xA1, 0x02);
    outb(0x21, 0x01);
    outb(0xA1, 0x01);
    
    // Mask all interrupts except Master PIC IRQ0 (Timer), IRQ1 (Keyboard), IRQ2 (Cascade to Slave), and Slave PIC IRQ12 (Mouse)
    // Master PIC: ~(1 | 2 | 4) = ~7 = 0xF8
    outb(0x21, 0xF8);
    // Slave PIC: ~(0x10) = ~16 = 0xEF
    outb(0xA1, 0xEF);
    
    idt_load();
    write_serial("[IDT] IDT populated with vectors.\n");
}

// --- MSR Helper Functions ---

// Filler: interrupt_handler got smaller in stage 38 (the terminal's newline,
// inlined here from the keyboard path, now stays out of line). It keeps the
// code after it where stage 37 had it, as elf_loader_pad does
// (kernel/sched/elf.c, tools/kernel_layout.sh).
__attribute__((naked, used, section(".text.ih_pad"))) static void ih_pad(void) {
    __asm__ volatile(".fill 1072, 1, 0xcc");   // stage 49: +784, the keyboard and mouse paths now leave through handle.c; stage 58: -16 (smp_timer_tick); stage 73: -16 (raw key codes)
}
