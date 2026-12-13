#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "spinlock.h"
#include "smp.h"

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
        // The bitmap is reached through the loader's window (first 2 GB) until
        // the HHDM is up, so it has to sit below 2 GB
        if (entry->type == LIMINE_MEMMAP_USABLE && entry->length >= pmm_bitmap_size &&
            entry->base + pmm_bitmap_size <= 0x80000000ULL) {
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
spinlock_t pmm_lock = SPINLOCK_INIT;

// First free page in the bitmap, or (size_t)-1 (pmm_lock held)
static size_t take_one_locked(void) {
    size_t start = pmm_last_allocated_index;
    for (size_t i = 0; i < pmm_total_pages; i++) {
        size_t idx = (start + i) % pmm_total_pages;
        if (!bitmap_test(idx)) {
            bitmap_set(idx);
            pmm_free_pages--;
            pmm_last_allocated_index = idx;
            return idx;
        }
    }
    return (size_t)-1;
}

static void give_back_locked(size_t index) {
    if (index < pmm_total_pages && bitmap_test(index)) {
        bitmap_clear(index);
        pmm_free_pages++;
    }
}

static inline uint64_t pmm_irq_off(void) {
    uint64_t fl;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(fl) : : "memory");
    return fl;
}

static inline void pmm_irq_restore(uint64_t fl) {
    if (fl & 0x200) __asm__ volatile("sti" : : : "memory");
}

// Each core keeps a small stack of free pages (a magazine). Taking or giving
// one is a local push or pop; only when the magazine runs empty or full does
// the core take pmm_lock, and then it moves SMP_PAGE_BATCH pages at once.
void* pmm_alloc_page() {
    if (smp_percpu_ready) {
        uint64_t fl = pmm_irq_off();
        struct cpu* c = this_cpu();
        if (c->page_mag_n == 0) {
            spin_lock(&pmm_lock);
            while (c->page_mag_n < SMP_PAGE_BATCH) {
                size_t idx = take_one_locked();
                if (idx == (size_t)-1) break;
                c->page_mag[c->page_mag_n++] = idx * PAGE_SIZE;
            }
            spin_unlock(&pmm_lock);
        }
        void* page = c->page_mag_n ? (void*)c->page_mag[--c->page_mag_n] : NULL;
        pmm_irq_restore(fl);
        return page;
    }
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    size_t idx = take_one_locked();
    spin_unlock_irqrestore(&pmm_lock, fl);
    return idx == (size_t)-1 ? NULL : (void*)(idx * PAGE_SIZE);
}

void pmm_free_page(void* addr) {
    size_t index = (size_t)addr / PAGE_SIZE;
    if (index >= pmm_total_pages) return;
    if (smp_percpu_ready) {
        uint64_t fl = pmm_irq_off();
        struct cpu* c = this_cpu();
        if (c->page_mag_n == SMP_PAGE_MAG) {
            spin_lock(&pmm_lock);
            for (int i = 0; i < SMP_PAGE_BATCH; i++) {
                give_back_locked(c->page_mag[--c->page_mag_n] / PAGE_SIZE);
            }
            spin_unlock(&pmm_lock);
        }
        c->page_mag[c->page_mag_n++] = index * PAGE_SIZE;
        pmm_irq_restore(fl);
        return;
    }
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    give_back_locked(index);
    spin_unlock_irqrestore(&pmm_lock, fl);
}

// Idle Hop: a core with nothing to run zeroes a few spare pages, so making a
// program's page tables, stack and data later skips the memset. Called from
// the idle loop; zeroes one page with interrupts off, so any interrupt waits
// at most one page. Returns 0 once this core's stock is full.
int pmm_prezero_one(void) {
    if (!smp_percpu_ready) return 0;
    uint64_t fl = pmm_irq_off();
    struct cpu* c = this_cpu();
    if (c->zero_mag_n >= SMP_ZERO_MAG) { pmm_irq_restore(fl); return 0; }
    void* p = pmm_alloc_page();
    if (!p) { pmm_irq_restore(fl); return 0; }
    memset((void*)((uint64_t)p + phys_mem_offset), 0, PAGE_SIZE);
    c->zero_mag[c->zero_mag_n++] = (uint64_t)p;
    pmm_irq_restore(fl);
    return 1;
}

void* pmm_alloc_zeroed(void) {
    if (smp_percpu_ready) {
        uint64_t fl = pmm_irq_off();
        struct cpu* c = this_cpu();
        if (c->zero_mag_n) {
            void* p = (void*)c->zero_mag[--c->zero_mag_n];
            c->zero_hits++;
            pmm_irq_restore(fl);
            return p;
        }
        c->zero_misses++;
        pmm_irq_restore(fl);
    }
    void* p = pmm_alloc_page();
    if (p) memset((void*)((uint64_t)p + phys_mem_offset), 0, PAGE_SIZE);
    return p;
}

// 2 MB of contiguous, 2 MB-aligned, zeroed memory for a large page, or NULL.
// A 2 MB block is 512 bits = eight 64-bit words of the bitmap that must all
// be zero. Scanned from the top of memory down, so large blocks come from
// the end that single pages reach last. Pages sitting in core magazines are
// already marked taken, so they are never handed out twice.
static size_t pmm_2m_hint = (size_t)-1;   // chunk to start the next search at
void* pmm_alloc_2m_zeroed(void) {
    size_t chunks = pmm_total_pages / 512;
    if (!chunks) return NULL;
    uint64_t* w = (uint64_t*)pmm_bitmap;
    size_t found = (size_t)-1;
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    size_t start = pmm_2m_hint < chunks ? pmm_2m_hint : chunks - 1;
    for (size_t n = 0; n < chunks; n++) {
        size_t c = (start + chunks - n) % chunks;
        if (c == 0) continue;             // never the low 2 MB
        uint64_t* q = &w[c * 8];
        if (q[0] | q[1] | q[2] | q[3] | q[4] | q[5] | q[6] | q[7]) continue;
        for (int i = 0; i < 8; i++) q[i] = ~0ULL;
        pmm_free_pages -= 512;
        pmm_2m_hint = c;
        found = c;
        break;
    }
    spin_unlock_irqrestore(&pmm_lock, fl);
    if (found == (size_t)-1) return NULL;
    uint64_t phys = (uint64_t)found * 512 * PAGE_SIZE;
    memset((void*)(phys + phys_mem_offset), 0, 512 * PAGE_SIZE);
    return (void*)phys;
}

void pmm_free_2m(void* addr) {
    size_t c = (size_t)addr / (512 * PAGE_SIZE);
    if (c == 0 || c >= pmm_total_pages / 512) return;
    uint64_t* q = &((uint64_t*)pmm_bitmap)[c * 8];
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    for (int i = 0; i < 8; i++) q[i] = 0;
    pmm_free_pages += 512;
    if (pmm_2m_hint == (size_t)-1 || c > pmm_2m_hint) pmm_2m_hint = c;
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

// Free pages, counting the ones cores keep in their magazines
size_t pmm_free_page_count(void) {
    size_t n = pmm_free_pages;
    for (int i = 0; i < cpu_count && i < SMP_MAX_CPUS; i++) n += cpus[i].page_mag_n + cpus[i].zero_mag_n;
    return n;
}
