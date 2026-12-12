#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "console.h"
#include "kstring.h"
#include "mm.h"
#include "gdt.h"
#include "idt.h"
#include "sched.h"

volatile uint64_t kernel_syscall_stack_top = 0;

process_t* ready_queue = NULL;
process_t* current_process = NULL;
int next_pid = 1;

void add_to_queue(process_t* proc) {
    if (ready_queue == NULL) {
        ready_queue = proc;
    } else {
        process_t* curr = ready_queue;
        while (curr->next != NULL) {
            curr = curr->next;
        }
        curr->next = proc;
    }
}

uint64_t schedule(uint64_t current_rsp) {
    write_serial("[Sched] schedule() called. Current PID: ");
    if (current_process) {
        write_serial_hex(current_process->id);
    } else {
        write_serial("NULL");
    }
    write_serial(", Ready Queue: ");
    if (ready_queue) {
        write_serial_hex(ready_queue->id);
        if (ready_queue->next) {
            write_serial(" -> ");
            write_serial_hex(ready_queue->next->id);
        }
    } else {
        write_serial("NULL");
    }
    write_serial("\n");

    if (ready_queue == NULL) {
        if (current_process != NULL && current_process->state != TASK_RUNNING && current_process->state != TASK_READY) {
            write_serial("[Sched] All tasks finished. Halting CPU.\n");
            printk("\n[Kernel] All processes exited. Halting CPU.\n");
            for (;;) {
                __asm__ volatile("hlt");
            }
        }
        return current_rsp;
    }
    
    if (current_process != NULL) {
        if (current_process->state == TASK_RUNNING || current_process->state == TASK_READY) {
            current_process->rsp = current_rsp;
            current_process->state = TASK_READY;
            add_to_queue(current_process);
        } else {
            write_serial(" - Process PID ");
            write_serial_hex(current_process->id);
            write_serial(" exited/blocked, not adding back.\n");
        }
    }
    
    process_t* next = ready_queue;
    ready_queue = ready_queue->next;
    next->next = NULL;
    
    next->state = TASK_RUNNING;
    current_process = next;
    
    uint64_t rsp0 = (uint64_t)next->kernel_stack + KERNEL_STACK_SIZE;
    tss_set_rsp0(rsp0);
    kernel_syscall_stack_top = rsp0;
    
    __asm__ volatile("mov %0, %%cr3" : : "r"(next->cr3));
    
    return next->rsp;
}

uint64_t create_process_pml4() {
    void* page = pmm_alloc_page();
    if (!page) return 0;
    
    uint64_t* new_pml4 = (uint64_t*)((uint64_t)page + HHDM_OFFSET);
    
    // Clear user space entries (0 - 255)
    memset(new_pml4, 0, 256 * sizeof(uint64_t));
    
    // Copy kernel space entries (256 - 511) from kernel_pml4
    memcpy(&new_pml4[256], &kernel_pml4[256], 256 * sizeof(uint64_t));
    
    return (uint64_t)page; // Return physical address
}

process_t* create_user_process(void (*entry_point)(), uint64_t user_stack_virt) {
    process_t* proc = (process_t*)kmalloc(sizeof(process_t));
    proc->id = next_pid++;
    proc->state = TASK_READY;
    proc->next = NULL;
    
    proc->kernel_stack = kmalloc(KERNEL_STACK_SIZE);
    proc->cr3 = create_process_pml4();
    
    for (int i = 0; i < MAX_FD; i++) {
        proc->fds[i].is_open = 0;
        proc->fds[i].offset = 0;
        proc->fds[i].size = 0;
        proc->fds[i].start_cluster = 0;
    }
    
    uint8_t* kstack_top = (uint8_t*)proc->kernel_stack + KERNEL_STACK_SIZE;
    struct regs* r = (struct regs*)(kstack_top - sizeof(struct regs));
    
    memset(r, 0, sizeof(struct regs));
    
    r->ss = 0x1B;                              // User Data
    r->rsp = user_stack_virt;                  // User stack
    r->rflags = 0x202;                         // IF = 1
    r->cs = 0x23;                              // User Code
    r->rip = (uint64_t)entry_point;
    
    proc->rsp = (uint64_t)r;
    
    return proc;
}

