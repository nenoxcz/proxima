#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "mm.h"
#include "spinlock.h"
#include "smp.h"

#define KERNEL_HEAP_START 0xffff900000000000ULL
#define KERNEL_HEAP_INITIAL_PAGES 256 // 1 MB

typedef struct heap_block {
    size_t size;               // size of data portion (excluding metadata)
    int is_free;               // status flag
    int padding;               // alignment padding
    struct heap_block* next;   // next block in list
    uint64_t reserved;         // pad block struct size to 32 bytes
} heap_block_t;

static heap_block_t* heap_start = NULL;
spinlock_t heap_lock = SPINLOCK_INIT;

void kheap_init() {
    // Map initial physical pages to virtual heap region
    for (uint64_t i = 0; i < KERNEL_HEAP_INITIAL_PAGES; i++) {
        void* phys = pmm_alloc_page();
        if (!phys) {
            write_serial("[Heap] [ERROR] Failed to allocate physical page for heap!\n");
            return;
        }
        vmm_map_page(kernel_pml4, KERNEL_HEAP_START + i * PAGE_SIZE, (uint64_t)phys, PTE_PRESENT | PTE_WRITE);
    }
    
    heap_start = (heap_block_t*)KERNEL_HEAP_START;
    heap_start->size = (KERNEL_HEAP_INITIAL_PAGES * PAGE_SIZE) - sizeof(heap_block_t);
    heap_start->is_free = 1;
    heap_start->next = NULL;
    
    write_serial("[Heap] Initialized kernel heap allocator.\n");
}

static void* kmalloc_locked(size_t size) {
    if (size == 0) return NULL;
    
    // Align to 16-byte boundary
    size = (size + 15) & ~15;
    
    heap_block_t* curr = heap_start;
    while (curr != NULL) {
        if (curr->is_free && curr->size >= size) {
            // Check if block can be split
            if (curr->size >= size + sizeof(heap_block_t) + 16) {
                heap_block_t* new_block = (heap_block_t*)((uintptr_t)curr + sizeof(heap_block_t) + size);
                new_block->size = curr->size - size - sizeof(heap_block_t);
                new_block->is_free = 1;
                new_block->next = curr->next;
                
                curr->size = size;
                curr->is_free = 0;
                curr->next = new_block;
            } else {
                curr->is_free = 0;
            }
            return (void*)((uintptr_t)curr + sizeof(heap_block_t));
        }
        curr = curr->next;
    }
    
    write_serial("[Heap] [WARNING] Kernel heap exhausted! Growing heap...\n");
    
    // Calculate required memory growth
    size_t required_space = size + sizeof(heap_block_t);
    size_t pages_needed = (required_space + PAGE_SIZE - 1) / PAGE_SIZE;
    
    // Find last block in heap
    heap_block_t* last = heap_start;
    while (last->next != NULL) {
        last = last->next;
    }
    
    // Address for the grown heap block
    uintptr_t grow_start_virt = (uintptr_t)last + sizeof(heap_block_t) + last->size;
    grow_start_virt = (grow_start_virt + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    
    for (size_t i = 0; i < pages_needed; i++) {
        void* phys = pmm_alloc_page();
        if (!phys) {
            write_serial("[Heap] [ERROR] Failed to allocate physical page for heap expansion!\n");
            return NULL;
        }
        vmm_map_page(kernel_pml4, grow_start_virt + i * PAGE_SIZE, (uint64_t)phys, PTE_PRESENT | PTE_WRITE);
    }
    
    heap_block_t* new_block = (heap_block_t*)grow_start_virt;
    new_block->size = (pages_needed * PAGE_SIZE) - sizeof(heap_block_t);
    new_block->is_free = 1;
    new_block->next = NULL;
    
    last->next = new_block;
    
    return kmalloc_locked(size);
}

static void kfree_locked(void* ptr) {
    
    heap_block_t* block = (heap_block_t*)((uintptr_t)ptr - sizeof(heap_block_t));
    block->is_free = 1;
    
    // Coalesce adjacent free blocks
    heap_block_t* curr = heap_start;
    while (curr != NULL) {
        while (curr->is_free && curr->next != NULL && curr->next->is_free) {
            if ((uintptr_t)curr + sizeof(heap_block_t) + curr->size == (uintptr_t)curr->next) {
                curr->size += sizeof(heap_block_t) + curr->next->size;
                curr->next = curr->next->next;
            } else {
                break;
            }
        }
        curr = curr->next;
    }
}


// Small blocks come from per-core caches first (Local Hop). Requests up
// to 2048 bytes are rounded up to a size class; a freed block of exactly a
// class size goes back to the freeing core's cache, up to SMP_HEAP_KEEP per
// class, and stays marked used in the shared list. Everything else, and
// every miss, goes through heap_lock as before.
static const uint32_t class_size[SMP_HEAP_CLASSES] = { 32, 64, 128, 256, 512, 1024, 2048 };

static int size_class(size_t size) {
    for (int i = 0; i < SMP_HEAP_CLASSES; i++) if (size <= class_size[i]) return i;
    return -1;
}

static inline uint64_t heap_irq_off(void) {
    uint64_t fl;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(fl) : : "memory");
    return fl;
}

static inline void heap_irq_restore(uint64_t fl) {
    if (fl & 0x200) __asm__ volatile("sti" : : : "memory");
}

void* kmalloc(size_t size) {
    int cls = size ? size_class(size) : -1;
    if (cls >= 0) {
        size = class_size[cls];
        if (smp_percpu_ready) {
            uint64_t fl = heap_irq_off();
            struct cpu* c = this_cpu();
            void* p = c->heap_cache[cls];
            if (p) {
                c->heap_cache[cls] = *(void**)p;
                c->heap_cache_n[cls]--;
                heap_irq_restore(fl);
                return p;
            }
            heap_irq_restore(fl);
        }
    }
    uint64_t fl = spin_lock_irqsave(&heap_lock);
    void* p = kmalloc_locked(size);
    spin_unlock_irqrestore(&heap_lock, fl);
    return p;
}

void kfree(void* ptr) {
    if (!ptr) return;
    heap_block_t* block = (heap_block_t*)((uintptr_t)ptr - sizeof(heap_block_t));
    if (smp_percpu_ready) {
        int cls = size_class(block->size);
        if (cls >= 0 && class_size[cls] == block->size) {
            uint64_t fl = heap_irq_off();
            struct cpu* c = this_cpu();
            if (c->heap_cache_n[cls] < SMP_HEAP_KEEP) {
                *(void**)ptr = c->heap_cache[cls];
                c->heap_cache[cls] = ptr;
                c->heap_cache_n[cls]++;
                heap_irq_restore(fl);
                return;
            }
            heap_irq_restore(fl);
        }
    }
    uint64_t fl = spin_lock_irqsave(&heap_lock);
    kfree_locked(ptr);
    spin_unlock_irqrestore(&heap_lock, fl);
}
