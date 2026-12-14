// uvm.c - a program's own memory: map, unmap and protect anonymous memory in
// the window [UVM_BASE, UVM_TOP). Everything here runs with the process's
// mm_lock held (the syscall dispatcher takes it), so two threads of one
// process never edit its page tables at once.
//
// Huge Hop: a block of 2 MB or more starts on a 2 MB boundary and its whole
// 2 MB pieces are large pages. Unmapping or protecting part of a large page
// first splits it into 512 small ones.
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

#define HUGE_SIZE   (512ULL * PAGE_SIZE)
#define PHYS_MASK   0x000FFFFFFFFFF000ULL
#define HUGE_MASK   0x000FFFFFFFE00000ULL

uint64_t anon_huge_pages, anon_small_pages;   // handed out, for `locks`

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

// Turn one 2 MB page into a table of 512 small ones with the same flags.
// 0 when no page is left for the table.
static int split_huge(uint64_t* pde) {
    void* t = pmm_alloc_page();
    if (!t) return 0;
    uint64_t* pt = (uint64_t*)((uint64_t)t + HHDM_OFFSET);
    uint64_t base = *pde & HUGE_MASK;
    uint64_t flags = *pde & (PTE_PRESENT | PTE_WRITE | PTE_USER | PTE_SHARED);
    for (int i = 0; i < 512; i++) pt[i] = (base + (uint64_t)i * PAGE_SIZE) | flags;
    *pde = (uint64_t)t | PTE_PRESENT | PTE_WRITE | PTE_USER;
    return 1;
}

static int in_window(uint64_t a, uint64_t len) {
    return a >= UVM_BASE && len <= UVM_TOP - UVM_BASE && a <= UVM_TOP - len;
}

// Walk [a, a+len) and apply op to each mapped page: UNMAP frees it,
// PROTECT sets or clears write access. Returns 1 when some mapping changed.
enum { OP_UNMAP, OP_PROTECT };
static int walk(process_t* g, uint64_t a, uint64_t len, int op, int writable, int* nomem) {
    uint64_t end = a + len, va = a;
    int changed = 0;
    while (va < end) {
        uint64_t* pde = pd_entry(g, va);
        uint64_t next2m = (va & ~(HUGE_SIZE - 1)) + HUGE_SIZE;
        if (!pde || !(*pde & PTE_PRESENT)) { va = next2m; continue; }
        if (*pde & PTE_HUGE) {
            if ((va & (HUGE_SIZE - 1)) == 0 && end - va >= HUGE_SIZE) {
                if (op == OP_UNMAP) {
                    if (!(*pde & PTE_SHARED)) {
                        pmm_free_2m((void*)(*pde & HUGE_MASK));
                        g->anon_bytes -= HUGE_SIZE;
                    }
                    *pde = 0;
                } else if (writable) {
                    *pde |= PTE_WRITE;
                } else {
                    *pde &= ~PTE_WRITE;
                }
                changed = 1;
                va = next2m;
                continue;
            }
            if (!split_huge(pde)) { *nomem = 1; return changed; }
            changed = 1;
        }
        uint64_t* pt = (uint64_t*)((*pde & PHYS_MASK) + HHDM_OFFSET);
        uint64_t stop = end < next2m ? end : next2m;
        for (; va < stop; va += PAGE_SIZE) {
            uint64_t* pte = &pt[(va >> 12) & 0x1FF];
            if (!(*pte & PTE_PRESENT)) continue;
            if (op == OP_UNMAP) {
                if (!(*pte & PTE_SHARED)) {
                    pmm_free_page((void*)(*pte & PHYS_MASK));
                    g->anon_bytes -= PAGE_SIZE;
                }
                *pte = 0;
            } else if (writable) {
                *pte |= PTE_WRITE;
            } else {
                *pte &= ~PTE_WRITE;
            }
            changed = 1;
        }
    }
    return changed;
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
    int nomem = 0;
    if (walk(g, a, len, OP_PROTECT, (prot & UVM_WRITE) != 0, &nomem))
        smp_tlb_shootdown(g->cr3);
    return nomem ? -PX_ENOMEM : 0;
}

// An empty page table under a 2 MB slot can give way to a large page
static int slot_free_for_huge(uint64_t* pde) {
    if (!(*pde & PTE_PRESENT)) return 1;
    if (*pde & PTE_HUGE) return 0;
    uint64_t* pt = (uint64_t*)((*pde & PHYS_MASK) + HHDM_OFFSET);
    for (int i = 0; i < 512; i++) if (pt[i] & PTE_PRESENT) return 0;
    pmm_free_page((void*)(*pde & PHYS_MASK));
    *pde = 0;
    return 1;
}

long uvm_map(process_t* g, uint64_t want, uint64_t len, int prot) {
    if (!len || len > UVM_TOP - UVM_BASE) return -PX_EINVAL;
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
        if (len >= HUGE_SIZE) at = (at + HUGE_SIZE - 1) & ~(HUGE_SIZE - 1);
        if (!in_window(at, len + PAGE_SIZE)) return -PX_ENOMEM;
        g->anon_next = at + len + PAGE_SIZE;   // one unmapped page after each block
    }
    uint64_t flags = PTE_PRESENT | PTE_USER | ((prot & UVM_WRITE) ? PTE_WRITE : 0);
    uint64_t* pml4 = tables(g);
    uint64_t off = 0;
    while (off < len) {
        uint64_t va = at + off;
        if ((va & (HUGE_SIZE - 1)) == 0 && len - off >= HUGE_SIZE) {
            uint64_t* pde = pd_entry_alloc(g, va);
            if (pde && slot_free_for_huge(pde)) {
                void* big = pmm_alloc_2m_zeroed();
                if (big) {
                    *pde = (uint64_t)big | flags | PTE_HUGE;
                    g->anon_bytes += HUGE_SIZE;
                    anon_huge_pages++;
                    off += HUGE_SIZE;
                    continue;
                }
            }
        }
        void* pg = pmm_alloc_zeroed();
        if (!pg) {
            uvm_unmap(g, at, off);
            return -PX_ENOMEM;
        }
        vmm_map_page(pml4, va, (uint64_t)pg, flags);
        g->anon_bytes += PAGE_SIZE;
        anon_small_pages++;
        off += PAGE_SIZE;
    }
    return (long)at;
}
