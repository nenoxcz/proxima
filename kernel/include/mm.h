#ifndef PROXIMA_MM_H
#define PROXIMA_MM_H
#include <stdint.h>
#include <stddef.h>
#include "limine.h"

#define PAGE_SIZE 4096
#define BOOTLOADER_OFFSET 0xffffffff80000000ULL
#define HHDM_OFFSET       0xffff800000000000ULL

#define PTE_PRESENT (1ULL << 0)
#define PTE_WRITE   (1ULL << 1)
#define PTE_USER    (1ULL << 2)
#define PTE_HUGE    (1ULL << 7)
#define PTE_SHARED  (1ULL << 9)   // available bit: page belongs to the file
#define PTE_LAZY    (1ULL << 10)  // available bit, entry not present: zero-filled on first touch
#define PTE_NX      (1ULL << 63)  // never executable (stage 41; harden.h pte_nx is 0 without NX)
                                  // cache, not to the program; never freed

// Physical memory manager (mm/pmm.c)
extern uint64_t phys_mem_offset;
void pmm_init(struct limine_memmap_response* response);
void* pmm_alloc_page(void);
void pmm_free_page(void* addr);
void* pmm_alloc_zeroed(void);   // a page that is already all zeros
int pmm_prezero_one(void);
void* pmm_alloc_2m_zeroed(void); // 2 MB aligned, contiguous, zeroed; NULL if none
void pmm_free_2m(void* addr);      // idle loop: zero one spare page; 0 when full
void pmm_rebase_bitmap(uint64_t old_offset, uint64_t new_offset);
size_t pmm_total_page_count(void);
extern size_t pmm_total_pages;   // up to the highest RAM address, holes included
size_t pmm_free_page_count(void);
size_t pmm_total_late(void);
void pmm_free_2m_late(void* addr);      // stage 73: the same as pmm_free_2m, out of line
int pmm_drain_local(void);        // another core asked for this core's cached pages
extern uint64_t pmm_reclaims, pmm_reclaimed;   // times memory ran out, pages got back

// Virtual memory manager (mm/vmm.c)
extern uint64_t* volatile kernel_pml4;
uint64_t* vmm_get_next_level(uint64_t* table, uint64_t index, int allocate);
void vmm_map_page(uint64_t* pml4, uint64_t virt, uint64_t phys, uint64_t flags);
uint64_t vmm_kernel_phys(uint64_t virt);
void vmm_init(void);

// Kernel heap (mm/heap.c)
void kheap_init(void);
void* kmalloc(size_t size);
void kfree(void* ptr);

#endif
