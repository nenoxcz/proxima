// kstack.c - Stage 41: kernel stacks with a guard below each one.
//
// Every program thread's kernel stack (16 KB) sits in its own 32 KB slot of
// a window of the kernel's address space: the lower 16 KB stay unmapped, so
// a kernel stack that runs over its end hits an empty page and the CPU
// stops it (a double fault on its own stack, harden.c) instead of the
// kernel silently writing over the next heap block. Freed stacks keep their
// pages and go on a free list, so starting a thread costs no page mapping
// once the window has warmed up.
#include <stdint.h>
#include "mm.h"
#include "spinlock.h"
#include "serial.h"
#include "px_cold.h"
#include "sched.h"
#include "kstack.h"
#include "harden.h"
#include "handle.h"
#include "kstring.h"

#define KERNEL_STACK_BYTES ((uint64_t)KERNEL_STACK_SIZE)

#define KSTACK_WINDOW 0xffff900040000000ULL   // beside the heap, NX like it
#define KSTACK_SLOT   0x8000ULL               // 16 KB guard + 16 KB stack
#define KSTACK_SLOTS  4096                    // 128 MB of address space

PX_BSS_LATE static spinlock_t ks_lock;
PX_BSS_LATE static uint32_t ks_next;               // slots handed out so far
PX_BSS_LATE static uint32_t ks_nfree;
PX_BSS_LATE static uint16_t* ks_free;            // KSTACK_SLOTS entries, made on first use

PX_SIDE void* kstack_alloc(void) {
    uint64_t fl = spin_lock_irqsave(&ks_lock);
    uint32_t slot;
    if (!ks_free) {
        spin_unlock_irqrestore(&ks_lock, fl);
        uint16_t* f = (uint16_t*)kmalloc(KSTACK_SLOTS * sizeof(uint16_t));
        if (!f) return 0;
        fl = spin_lock_irqsave(&ks_lock);
        if (!ks_free) ks_free = f; else kfree(f);
    }
    if (ks_nfree) {
        slot = ks_free[--ks_nfree];
        spin_unlock_irqrestore(&ks_lock, fl);
        return (void*)(KSTACK_WINDOW + (uint64_t)slot * KSTACK_SLOT + KSTACK_SLOT - KERNEL_STACK_BYTES);
    }
    if (ks_next >= KSTACK_SLOTS) {
        spin_unlock_irqrestore(&ks_lock, fl);
        return 0;
    }
    slot = ks_next++;
    spin_unlock_irqrestore(&ks_lock, fl);
    uint64_t base = KSTACK_WINDOW + (uint64_t)slot * KSTACK_SLOT + KSTACK_SLOT - KERNEL_STACK_BYTES;
    for (uint64_t off = 0; off < KERNEL_STACK_BYTES; off += PAGE_SIZE) {
        void* phys = pmm_alloc_page();
        if (!phys) {                           // give back what this slot got
            for (uint64_t o = 0; o < off; o += PAGE_SIZE) {
                uint64_t p = vmm_kernel_phys(base + o);
                vmm_map_page(kernel_pml4, base + o, 0, 0);
                pmm_free_page((void*)p);
            }
            __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax", "memory");
            return 0;                          // (the slot itself is not reused)
        }
        vmm_map_page(kernel_pml4, base + off, (uint64_t)phys, PTE_PRESENT | PTE_WRITE | pte_nx);
    }
    return (void*)base;
}

// Stage 42: a process that holds handles (handle.c) is named here against
// its leader's stack, so the reaper's kstack_free lets its handles go
// without a line more in the scheduler's reaper
PX_BSS_LATE static process_t** ks_owner;           // KSTACK_SLOTS entries, made on first use

PX_SIDE void kstack_set_owner(void* stack, process_t* p) {
    if (!stack) return;
    uint64_t slot = ((uint64_t)stack - KSTACK_WINDOW) / KSTACK_SLOT;
    if (slot >= KSTACK_SLOTS) return;
    if (!ks_owner) {
        process_t** o = (process_t**)kmalloc(KSTACK_SLOTS * sizeof(process_t*));
        if (!o) return;
        memset(o, 0, KSTACK_SLOTS * sizeof(process_t*));
        uint64_t fl = spin_lock_irqsave(&ks_lock);
        if (!ks_owner) { ks_owner = o; o = 0; }
        spin_unlock_irqrestore(&ks_lock, fl);
        kfree(o);
    }
    ks_owner[slot] = p;
}

PX_SIDE void kstack_free(void* stack) {
    if (!stack) return;
    uint64_t slot = ((uint64_t)stack - KSTACK_WINDOW) / KSTACK_SLOT;
    if (ks_owner && slot < KSTACK_SLOTS && ks_owner[slot]) {
        process_t* o = ks_owner[slot];
        ks_owner[slot] = 0;
        handle_process_gone(o);         // still allocated: freed after this
    }
    uint64_t fl = spin_lock_irqsave(&ks_lock);
    ks_free[ks_nfree++] = (uint16_t)slot;
    spin_unlock_irqrestore(&ks_lock, fl);
}
