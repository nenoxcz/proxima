// uvm.c - a program's own memory: map, unmap and protect anonymous memory in
// the window [UVM_BASE, UVM_TOP). Everything here runs with the process's
// mm_lock held (the syscall dispatcher takes it), so two threads of one
// process never edit its page tables at once.
//
// Huge Hop: a block of 2 MB or more starts on a 2 MB boundary and its whole
// 2 MB pieces are large pages. Unmapping or protecting part of a large page
// first splits it into 512 small ones.
//
// Lazy Hop: map only reserves. Each entry is written "not present, lazy"
// (PTE_LAZY) and gets a zeroed page the first time the program touches it
// (uvm_fault, from the page fault handler). A 1 MB thread stack that uses
// 8 KB costs 8 KB. A small page fault fills its aligned 32 KB neighbourhood
// at once, so walking through fresh memory takes one fault per 8 pages.
//
// After pages go away or lose write access, every core that has this
// process's page tables loaded flushes its TLB before the call returns
// (smp_tlb_shootdown), so no thread keeps using memory that was given back.
#include <stdint.h>
#include "mm.h"
#include "sched.h"
#include "smp.h"
#include "syscall.h"
#include "uvm.h"
#include "serial.h"
#include "harden.h"
#include "px_cold.h"
#include "app.h"

#define HUGE_SIZE   (512ULL * PAGE_SIZE)
#define PHYS_MASK   0x000FFFFFFFFFF000ULL
#define HUGE_MASK   0x000FFFFFFFE00000ULL

uint64_t anon_huge_pages, anon_small_pages;   // filled, for `locks`
uint64_t anon_faults;                         // first touches that filled memory

#define FAULT_AROUND 8                        // small pages filled per fault

void uvm_lock(process_t* g) {
    while (__atomic_exchange_n(&g->mm_lock.locked, 1, __ATOMIC_ACQUIRE)) {
        LOCKSTAT_ADD(g->mm_lock.contended, 1);
        while (__atomic_load_n(&g->mm_lock.locked, __ATOMIC_RELAXED)) {
            smp_tlb_service();   // the holder may be waiting for our TLB flush
            __asm__ volatile("pause");
        }
    }
    LOCKSTAT_ADD(g->mm_lock.acquired, 1);
    g->mm_owner = this_cpu()->index + 1;
}

void uvm_unlock(process_t* g) {
    g->mm_owner = 0;
    spin_unlock(&g->mm_lock);
}

int uvm_lock_mine(process_t* g) {
    return __atomic_load_n(&g->mm_lock.locked, __ATOMIC_ACQUIRE) &&
           g->mm_owner == this_cpu()->index + 1;
}

static inline int lazy(uint64_t e) { return !(e & PTE_PRESENT) && (e & PTE_LAZY); }

static inline uint64_t* tables(process_t* g) {
    return (uint64_t*)(g->cr3 + HHDM_OFFSET);
}

// The page directory entry that covers va, or NULL when none exists
static uint64_t* pd_entry(process_t* g, uint64_t va) {
    uint64_t* pml4 = tables(g);
    uint64_t e = pml4[(va >> 39) & 0x1FF];
    if (!(e & PTE_PRESENT)) return 0;
    uint64_t* pdpt = (uint64_t*)((e & PHYS_MASK) + HHDM_OFFSET);
    e = pdpt[(va >> 30) & 0x1FF];
    if (!(e & PTE_PRESENT) || (e & PTE_HUGE)) return 0;
    uint64_t* pd = (uint64_t*)((e & PHYS_MASK) + HHDM_OFFSET);
    return &pd[(va >> 21) & 0x1FF];
}

// Same, creating the upper tables when they are missing
static uint64_t* pd_entry_alloc(process_t* g, uint64_t va) {
    uint64_t* pdpt = vmm_get_next_level(tables(g), (va >> 39) & 0x1FF, 1);
    if (!pdpt || (pdpt[(va >> 30) & 0x1FF] & PTE_HUGE)) return 0;
    uint64_t* pd = vmm_get_next_level(pdpt, (va >> 30) & 0x1FF, 1);
    return pd ? &pd[(va >> 21) & 0x1FF] : 0;
}

// always_inline: both callers took it in up to stage 45; outlined (stage 46
// changed uvm_fault), it landed at the end of .text
// Turn one 2 MB page into a table of 512 small ones with the same flags.
// 0 when no page is left for the table.
__attribute__((always_inline)) static inline int split_huge(uint64_t* pde) {
    void* t = pmm_alloc_page();
    if (!t) return 0;
    uint64_t* pt = (uint64_t*)((uint64_t)t + HHDM_OFFSET);
    if (lazy(*pde)) {          // a reserved 2 MB piece becomes 512 reserved pages
        uint64_t flags = *pde & (PTE_LAZY | PTE_WRITE | PTE_USER | PTE_NX);
        for (int i = 0; i < 512; i++) pt[i] = flags;
        *pde = (uint64_t)t | PTE_PRESENT | PTE_WRITE | PTE_USER;
        return 1;
    }
    uint64_t base = *pde & HUGE_MASK;
    uint64_t flags = *pde & (PTE_PRESENT | PTE_WRITE | PTE_USER | PTE_SHARED | PTE_NX);
    for (int i = 0; i < 512; i++) pt[i] = (base + (uint64_t)i * PAGE_SIZE) | flags;
    *pde = (uint64_t)t | PTE_PRESENT | PTE_WRITE | PTE_USER;
    return 1;
}

static int in_window(uint64_t a, uint64_t len) {
    return a >= UVM_BASE && len <= UVM_TOP - UVM_BASE && a <= UVM_TOP - len;
}

// Walk [a, a+len) and apply op to each page, filled or only reserved:
// UNMAP gives it back, PROTECT sets or clears write access. Returns 1 when a
// present mapping changed (reserved entries are never in any TLB).
enum { OP_UNMAP, OP_PROTECT };
static uint64_t apply(process_t* g, uint64_t e, uint64_t size, int op, int prot, int* flush) {
    int present = (e & PTE_PRESENT) != 0;
    if (present) *flush = 1;
    if (op == OP_UNMAP) {
        if (!(e & PTE_SHARED)) {
            if (present) {
                if (size == HUGE_SIZE) pmm_free_2m((void*)(e & HUGE_MASK));
                else pmm_free_page((void*)(e & PHYS_MASK));
            }
            g->anon_bytes -= size;
        }
        return 0;
    }
    e = (prot & UVM_WRITE) ? (e | PTE_WRITE) : (e & ~PTE_WRITE);
    return (prot & UVM_EXEC) ? (e & ~PTE_NX) : (e | pte_nx);
}

static int walk(process_t* g, uint64_t a, uint64_t len, int op, int prot, int* nomem) {
    uint64_t end = a + len, va = a;
    int flush = 0;
    while (va < end) {
        uint64_t* pde = pd_entry(g, va);
        uint64_t next2m = (va & ~(HUGE_SIZE - 1)) + HUGE_SIZE;
        if (!pde || !*pde) { va = next2m; continue; }
        if ((*pde & PTE_HUGE) || lazy(*pde)) {
            if ((va & (HUGE_SIZE - 1)) == 0 && end - va >= HUGE_SIZE) {
                *pde = apply(g, *pde, HUGE_SIZE, op, prot, &flush);
                va = next2m;
                continue;
            }
            if (*pde & PTE_PRESENT) flush = 1;
            if (!split_huge(pde)) { *nomem = 1; return flush; }
        }
        uint64_t* pt = (uint64_t*)((*pde & PHYS_MASK) + HHDM_OFFSET);
        uint64_t stop = end < next2m ? end : next2m;
        for (; va < stop; va += PAGE_SIZE) {
            uint64_t* pte = &pt[(va >> 12) & 0x1FF];
            if (*pte) *pte = apply(g, *pte, PAGE_SIZE, op, prot, &flush);
        }
    }
    return flush;
}

long uvm_unmap(process_t* g, uint64_t a, uint64_t len) {
    len = (len + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    if ((a & (PAGE_SIZE - 1)) || !len || !in_window(a, len)) return -PX_EINVAL;
    int nomem = 0;
    if (walk(g, a, len, OP_UNMAP, 0, &nomem)) smp_tlb_shootdown(g->cr3);
    return nomem ? -PX_ENOMEM : 0;
}

long uvm_protect(process_t* g, uint64_t a, uint64_t len, int prot) {
    len = (len + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    if ((a & (PAGE_SIZE - 1)) || !len || !in_window(a, len)) return -PX_EINVAL;
    if ((prot & UVM_WRITE) && (prot & UVM_EXEC)) return -PX_EPERM;   // W^X
    int nomem = 0;
    if (walk(g, a, len, OP_PROTECT, prot, &nomem))
        smp_tlb_shootdown(g->cr3);
    return nomem ? -PX_ENOMEM : 0;
}

// An empty page table under a 2 MB slot can give way to a large page
static int slot_free_for_huge(uint64_t* pde) {
    if (!*pde) return 1;
    if ((*pde & PTE_HUGE) || lazy(*pde)) return 0;
    uint64_t* pt = (uint64_t*)((*pde & PHYS_MASK) + HHDM_OFFSET);
    for (int i = 0; i < 512; i++) if (pt[i]) return 0;   // filled or reserved
    pmm_free_page((void*)(*pde & PHYS_MASK));
    *pde = 0;
    return 1;
}

PX_SIDE long uvm_map(process_t* g, uint64_t want, uint64_t len, int prot) {
    if (!len || len > UVM_TOP - UVM_BASE) return -PX_EINVAL;
    if ((prot & UVM_WRITE) && (prot & UVM_EXEC)) return -PX_EPERM;   // W^X
    len = (len + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    if (len > UVM_LIMIT || g->anon_bytes + len > UVM_LIMIT) return -PX_ENOMEM;
    if (!g->anon_next) g->anon_next = UVM_BASE;
    uint64_t at;
    if (prot & UVM_FIXED) {
        if ((want & (PAGE_SIZE - 1)) || !in_window(want, len)) return -PX_EINVAL;
        long r = uvm_unmap(g, want, len);   // a fixed mapping replaces what was there
        if (r < 0) return r;
        at = want;
        if (at + len + PAGE_SIZE > g->anon_next) g->anon_next = at + len + PAGE_SIZE;
    } else {
        at = g->anon_next;
        if (len >= HUGE_SIZE && !(prot & UVM_SMALL)) at = (at + HUGE_SIZE - 1) & ~(HUGE_SIZE - 1);
        if (!in_window(at, len + PAGE_SIZE)) return -PX_ENOMEM;
        g->anon_next = at + len + PAGE_SIZE;   // one unmapped page after each block
    }
    // Reserve only: pages come on first touch (uvm_fault)
    uint64_t flags = PTE_LAZY | PTE_USER | ((prot & UVM_WRITE) ? PTE_WRITE : 0) | ((prot & UVM_EXEC) ? 0 : pte_nx);
    uint64_t off = 0;
    while (off < len) {
        uint64_t va = at + off;
        uint64_t* pde = pd_entry_alloc(g, va);
        if (!pde) goto nomem;
        if (!(prot & UVM_SMALL) && (va & (HUGE_SIZE - 1)) == 0 && len - off >= HUGE_SIZE &&
            slot_free_for_huge(pde)) {
            *pde = flags | PTE_HUGE;
            g->anon_bytes += HUGE_SIZE;
            off += HUGE_SIZE;
            continue;
        }
        if (!*pde) {                       // a page table for this 2 MB slot
            void* t = pmm_alloc_zeroed();
            if (!t) goto nomem;
            *pde = (uint64_t)t | PTE_PRESENT | PTE_WRITE | PTE_USER;
        }
        uint64_t* pt = (uint64_t*)((*pde & PHYS_MASK) + HHDM_OFFSET);
        uint64_t stop = (va & ~(HUGE_SIZE - 1)) + HUGE_SIZE;
        if (stop > at + len) stop = at + len;
        for (; va < stop; va += PAGE_SIZE) {
            pt[(va >> 12) & 0x1FF] = flags;
            g->anon_bytes += PAGE_SIZE;
        }
        off = va - at;
    }
    return (long)at;
nomem:
    if (off) uvm_unmap(g, at, off);
    return -PX_ENOMEM;
}

// Page fault on va: fill a reserved page (and its reserved neighbours), or
// a reserved 2 MB piece. Runs from the fault handler with interrupts off;
// takes mm_lock unless this core holds it already (a fault inside a call).
PX_SIDE int uvm_fault(uint64_t va, int write, int exec) {
    process_t* cur = this_cpu()->current;
    if (!cur) return 0;
    // Below the window: a program page checked on first use (stage 46)
    if (va < UVM_BASE || va >= UVM_TOP) return app_exe_fault(cur, va, write, exec);
    process_t* g = proc_group(cur);
    int mine = uvm_lock_mine(g);
    if (!mine) uvm_lock(g);
    int ok = 0;
    uint64_t* pde = pd_entry(g, va);
    if (!pde || !*pde) goto out;
    if (lazy(*pde)) {
        if ((write && !(*pde & PTE_WRITE)) || (exec && (*pde & PTE_NX))) goto out;
        void* big = pmm_alloc_2m_zeroed();
        if (big) {
            *pde = (uint64_t)big | PTE_PRESENT | PTE_HUGE | (*pde & (PTE_USER | PTE_WRITE | PTE_NX));
            anon_huge_pages++;
            anon_faults++;
            ok = 1;
            goto out;
        }
        if (!split_huge(pde)) goto out;   // no 2 MB block free: fill small pages instead
    }
    if (*pde & PTE_HUGE) { ok = (!write || (*pde & PTE_WRITE)) && !(exec && (*pde & PTE_NX)); goto out; }  // another thread filled it
    uint64_t* pt = (uint64_t*)((*pde & PHYS_MASK) + HHDM_OFFSET);
    int idx = (int)((va >> 12) & 0x1FF);
    uint64_t e = pt[idx];
    if (e & PTE_PRESENT) { ok = (!write || (e & PTE_WRITE)) && !(exec && (e & PTE_NX)); goto out; }
    if (!lazy(e) || (write && !(e & PTE_WRITE)) || (exec && (e & PTE_NX))) goto out;
    int first = idx & ~(FAULT_AROUND - 1);
    for (int i = first; i < first + FAULT_AROUND; i++) {
        if (!lazy(pt[i])) continue;
        void* pg = pmm_alloc_zeroed();
        if (!pg) { if (i == idx) goto out; continue; }
        pt[i] = (uint64_t)pg | PTE_PRESENT | (pt[i] & (PTE_USER | PTE_WRITE | PTE_NX));
        anon_small_pages++;
    }
    anon_faults++;
    ok = 1;
out:
    if (!mine) uvm_unlock(g);
    if (!ok && va >= UVM_BASE) {   // the program is about to be stopped: say why
        write_serial("[UVM] fault not filled at "); write_serial_hex(va);
        write_serial(pde ? " pde " : " no pd"); if (pde) write_serial_hex(*pde);
        write_serial(" free pages "); write_serial_hex(pmm_free_page_count());
        write_serial(" 2MB "); write_serial_hex(anon_huge_pages); write_serial(" 4KB "); write_serial_hex(anon_small_pages);
        write_serial("\n");
    }
    return ok;
}

// Fillers where walk, uvm_map and uvm_fault were before stage 41 (they took
// the run/no-run bit and moved beside the cold code with PX_SIDE), so the
// code after them stays where stage 40 had it (kernel/layout.order)
PX_PAD(uvm_map_pad, 1008)
PX_PAD(uvm_fault_pad, 2304)
