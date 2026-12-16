#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "serial.h"
#include "fb.h"
#include "mm.h"
#include "cpu.h"

// --- Virtual Memory Manager (VMM) ---


uint64_t* vmm_get_next_level(uint64_t* table, uint64_t index, int allocate) {
    if (table[index] & PTE_PRESENT) {
        uint64_t phys = table[index] & ~0xFFFULL;
        return (uint64_t*)(phys + phys_mem_offset);
    }
    if (!allocate) return NULL;
    
    void* page = pmm_alloc_zeroed();
    if (!page) return NULL;
    
    uint64_t* virt = (uint64_t*)((uint64_t)page + phys_mem_offset);
    
    table[index] = ((uint64_t)page) | PTE_PRESENT | PTE_WRITE | PTE_USER;
    return virt;
}

void vmm_map_page(uint64_t* pml4, uint64_t virt, uint64_t phys, uint64_t flags) {
    uint64_t pml4_idx = (virt >> 39) & 0x1FF;
    uint64_t pdpt_idx = (virt >> 30) & 0x1FF;
    uint64_t pd_idx   = (virt >> 21) & 0x1FF;
    uint64_t pt_idx   = (virt >> 12) & 0x1FF;
    
    uint64_t* pdpt = vmm_get_next_level(pml4, pml4_idx, 1);
    uint64_t* pd   = vmm_get_next_level(pdpt, pdpt_idx, 1);
    
    if (flags & PTE_HUGE) {
        pd[pd_idx] = phys | flags;
        return;
    }
    
    uint64_t* pt = vmm_get_next_level(pd, pd_idx, 1);
    pt[pt_idx] = phys | flags;
}

uint64_t* volatile kernel_pml4 = NULL;

// Physical address behind a kernel address: the direct map is a subtraction,
// anything else (the kernel heap) is looked up in the kernel's tables.
// 0 when nothing is mapped there.
uint64_t vmm_kernel_phys(uint64_t virt) {
    const uint64_t mask = 0x000FFFFFFFFFF000ULL;
    if (virt >= HHDM_OFFSET && virt < 0xffff900000000000ULL) return virt - HHDM_OFFSET;
    uint64_t* t = kernel_pml4;
    if (!t) return 0;
    uint64_t e = t[(virt >> 39) & 0x1FF];
    if (!(e & PTE_PRESENT)) return 0;
    t = (uint64_t*)((e & mask) + HHDM_OFFSET);
    e = t[(virt >> 30) & 0x1FF];
    if (!(e & PTE_PRESENT)) return 0;
    if (e & PTE_HUGE) return (e & 0x000FFFFFC0000000ULL) + (virt & 0x3FFFFFFFULL);
    t = (uint64_t*)((e & mask) + HHDM_OFFSET);
    e = t[(virt >> 21) & 0x1FF];
    if (!(e & PTE_PRESENT)) return 0;
    if (e & PTE_HUGE) return (e & 0x000FFFFFFFE00000ULL) + (virt & 0x1FFFFFULL);
    t = (uint64_t*)((e & mask) + HHDM_OFFSET);
    e = t[(virt >> 12) & 0x1FF];
    if (!(e & PTE_PRESENT)) return 0;
    return (e & mask) + (virt & 0xFFFULL);
}

void vmm_init() {
    void* pml4_page = pmm_alloc_page();
    kernel_pml4 = (uint64_t*)((uint64_t)pml4_page + phys_mem_offset);
    for (int i = 0; i < 512; i++) kernel_pml4[i] = 0;
    
    // 2. Map Higher-Half Direct Map (HHDM): all of physical memory, at least
    // 4 GB (devices sit just under 4 GB). 1 GB pages when the CPU has them:
    // 4 page table entries cover 4 GB, and a TLB miss walks one level less.
    uint64_t top = (uint64_t)pmm_total_page_count() * 4096;
    if (top < 0x100000000ULL) top = 0x100000000ULL;
    if (cpu_has(CPUF_PAGE1G)) {
        top = (top + 0x3FFFFFFFULL) & ~0x3FFFFFFFULL;
        for (uint64_t addr = 0; addr < top; addr += 0x40000000ULL) {
            uint64_t v = HHDM_OFFSET + addr;
            uint64_t* pdpt = vmm_get_next_level(kernel_pml4, (v >> 39) & 0x1FF, 1);
            pdpt[(v >> 30) & 0x1FF] = addr | PTE_PRESENT | PTE_WRITE | PTE_HUGE;
        }
    } else {
        top = (top + 0x1FFFFFULL) & ~0x1FFFFFULL;
        for (uint64_t addr = 0; addr < top; addr += 0x200000) {
            vmm_map_page(kernel_pml4, HHDM_OFFSET + addr, addr, PTE_PRESENT | PTE_WRITE | PTE_HUGE);
        }
    }
    
    // 3. Map kernel text & data (and bootloader-allocated stack)
    for (uint64_t addr = 0; addr < 0x80000000ULL; addr += 0x200000) {
        vmm_map_page(kernel_pml4, 0xffffffff80000000ULL + addr, addr, PTE_PRESENT | PTE_WRITE | PTE_HUGE);
    }
    
    // 4. Map the GOP framebuffer base
    uint64_t fb_hhdm = 0;
    if (fb) {
        uint64_t fb_virt = (uint64_t)fb->address;
        uint64_t fb_phys = 0;
        if (fb_virt >= HHDM_OFFSET) {
            fb_phys = fb_virt - HHDM_OFFSET;
        } else if (fb_virt >= BOOTLOADER_OFFSET) {
            fb_phys = fb_virt - BOOTLOADER_OFFSET;
        } else {
            fb_phys = fb_virt;
        }
        uint64_t fb_size = fb->pitch * fb->height;
        for (uint64_t offset = 0; offset < fb_size; offset += 0x200000) {
            vmm_map_page(kernel_pml4, fb_virt + offset, fb_phys + offset, PTE_PRESENT | PTE_WRITE | PTE_HUGE);
        }
        // Also map it in the higher half. Process page tables only share the
        // kernel half (PML4 entries 256-511), so drawing from a timer or
        // keyboard interrupt while a user task's CR3 is loaded needs this.
        // (Only needed when it lies above the HHDM; mapping 2 MB pages
        // inside a 1 GB page would treat that page as a table.)
        if (fb_phys + fb_size > top)
            for (uint64_t offset = 0; offset < fb_size; offset += 0x200000) {
                vmm_map_page(kernel_pml4, HHDM_OFFSET + fb_phys + offset, fb_phys + offset, PTE_PRESENT | PTE_WRITE | PTE_HUGE);
            }
        fb_hhdm = HHDM_OFFSET + fb_phys;
    }
    
    // Swap CR3 to new page table
    __asm__ volatile("mov %0, %%cr3" : : "r"((uint64_t)pml4_page));
    
    // Switch physical memory offset to HHDM
    phys_mem_offset = HHDM_OFFSET;
    pmm_rebase_bitmap(BOOTLOADER_OFFSET, HHDM_OFFSET);
    kernel_pml4 = (uint64_t*)((uint64_t)kernel_pml4 - BOOTLOADER_OFFSET + HHDM_OFFSET);
    if (fb_hhdm) {
        fb->address = (void*)fb_hhdm;
    }
    
    write_serial("[VMM] Page tables swapped successfully and HHDM mapped.\n");
}

// --- Kernel Heap Allocator (Free-List Allocator) ---
