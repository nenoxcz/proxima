#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "spinlock.h"

// --- Physical Memory Manager (PMM) ---
uint64_t phys_mem_offset = BOOTLOADER_OFFSET;
static uint8_t* pmm_bitmap = NULL;
static size_t pmm_total_pages = 0;
static size_t pmm_free_pages = 0;
static size_t pmm_bitmap_size = 0;
static size_t pmm_usable_pages = 0; // RAM the allocator can hand out (excludes MMIO holes)

void bitmap_set(size_t index) {
    pmm_bitmap[index / 8] |= (1 << (index % 8));
}


void bitmap_clear(size_t index) {
    pmm_bitmap[index / 8] &= ~(1 << (index % 8));
}

int bitmap_test(size_t index) {
    return (pmm_bitmap[index / 8] & (1 << (index % 8))) != 0;
}

void pmm_init(struct limine_memmap_response* response) {
    uint64_t max_addr = 0;
    for (uint64_t i = 0; i < response->entry_count; i++) {
        struct limine_memmap_entry* entry = response->entries[i];
        uint64_t end_addr = entry->base + entry->length;
        if (end_addr > max_addr) {
            max_addr = end_addr;
        }
    }
    
    pmm_total_pages = max_addr / PAGE_SIZE;
    pmm_bitmap_size = (pmm_total_pages + 7) / 8;
    
    uint64_t bitmap_phys = 0;
    for (uint64_t i = 0; i < response->entry_count; i++) {
        struct limine_memmap_entry* entry = response->entries[i];
        if (entry->type == LIMINE_MEMMAP_USABLE && entry->length >= pmm_bitmap_size) {
            bitmap_phys = entry->base;
            entry->base += pmm_bitmap_size;
            entry->length -= pmm_bitmap_size;
            break;
        }
    }
    
    if (bitmap_phys == 0) {
        write_serial("[PMM] [ERROR] Failed to allocate memory for PMM bitmap!\n");
        return;
    }
    
    // Use BOOTLOADER_OFFSET early on to initialize
    pmm_bitmap = (uint8_t*)(bitmap_phys + phys_mem_offset);
    
    for (size_t i = 0; i < pmm_bitmap_size; i++) {
        pmm_bitmap[i] = 0xFF;
    }
    
    pmm_free_pages = 0;
    for (uint64_t i = 0; i < response->entry_count; i++) {
        struct limine_memmap_entry* entry = response->entries[i];
        if (entry->type == LIMINE_MEMMAP_USABLE) {
            size_t start_page = entry->base / PAGE_SIZE;
            size_t page_count = entry->length / PAGE_SIZE;
            for (size_t p = 0; p < page_count; p++) {
                bitmap_clear(start_page + p);
                pmm_free_pages++;
            }
        }
    }
    pmm_usable_pages = pmm_free_pages;
    // Prevent first 8MB (0x0 to 0x800000) from ever being allocated.
    // This protects Page 0 (NULL safety), Low Memory, and the Kernel itself.
    uint64_t reserve_pages = 0x800000 / PAGE_SIZE; // 2048 pages (8MB)
    for (size_t p = 0; p < reserve_pages; p++) {
        if (!bitmap_test(p)) {
            bitmap_set(p);
            pmm_free_pages--;
        }
    }
    
    write_serial("[PMM] Initialized physical bitmap allocator.\n");
}

static size_t pmm_last_allocated_index = 0;
static spinlock_t pmm_lock = SPINLOCK_INIT;

void* pmm_alloc_page() {
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    size_t start = pmm_last_allocated_index;
    for (size_t i = 0; i < pmm_total_pages; i++) {
        size_t idx = (start + i) % pmm_total_pages;
        if (!bitmap_test(idx)) {
            bitmap_set(idx);
            pmm_free_pages--;
            pmm_last_allocated_index = idx;
            spin_unlock_irqrestore(&pmm_lock, fl);
            return (void*)(idx * PAGE_SIZE);
        }
    }
    spin_unlock_irqrestore(&pmm_lock, fl);
    return NULL;
}

void pmm_free_page(void* addr) {
    size_t index = (size_t)addr / PAGE_SIZE;
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    if (index < pmm_total_pages && bitmap_test(index)) {
        bitmap_clear(index);
        pmm_free_pages++;
    }
    spin_unlock_irqrestore(&pmm_lock, fl);
}


// Move the bitmap pointer when the kernel switches its physical-memory window
void pmm_rebase_bitmap(uint64_t old_offset, uint64_t new_offset) {
    pmm_bitmap = (uint8_t*)((uint64_t)pmm_bitmap - old_offset + new_offset);
}

// Usable RAM in pages. The bitmap itself spans up to the highest address in
// the memory map, which includes firmware/MMIO regions near 4GB.
size_t pmm_total_page_count(void) {
    return pmm_usable_pages;
}

size_t pmm_free_page_count(void) {
    return pmm_free_pages;
}
