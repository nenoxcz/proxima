// Kernel heap (kmalloc / kfree)
//
// Every block has a 32-byte header in front of it and knows its neighbour in
// memory on both sides (boundary tags), so a free merges with the free blocks
// next to it in constant time. Free blocks sit on segregated lists, one per
// power of two, with a bitmap of the lists that hold anything: kmalloc looks
// at the list for the size asked and, failing that, takes the first block of
// the next list up that has one. Neither call walks the whole heap.
//
// The old allocator walked one list of every block, used or not, on each
// kmalloc and each kfree. With a few thousand small blocks in the heap that
// cost about 50 us per kernel stack, which made a thread take ~0.15 ms to
// start (see RABBIT_HOP stage 13).
//
// On top sit per-core caches (Local Hop): blocks of a size class, freed on a
// core, are kept there for the next kmalloc of that class on the same core,
// with no lock. Classes run from 32 bytes to 16 KB (a kernel stack).
#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "mm.h"
#include "spinlock.h"
#include "harden.h"
#include "px_cold.h"
#include "smp.h"

#define KERNEL_HEAP_START 0xffff900000000000ULL
#define KERNEL_HEAP_INITIAL_PAGES 256 // 1 MB
#define HEAP_GROW_MIN (256 * 1024)    // grow in steps of at least this

typedef struct heap_block {
    size_t size;                    // bytes after the header (a multiple of 16)
    uint32_t is_free;
    uint32_t magic;                 // HEAP_MAGIC: catches a kfree of a bad pointer
    struct heap_block* prev_phys;   // the block just below in memory, NULL for the first
    uint64_t reserved;              // header stays 32 bytes, payload 16-aligned
} heap_block_t;

// A free block keeps its list links in its own payload
typedef struct free_links {
    heap_block_t* next;
    heap_block_t* prev;
} free_links_t;

#define HDR          sizeof(heap_block_t)
#define MIN_PAYLOAD  32               // room for the links and a little more
#define HEAP_MAGIC   0x48454150u      // "HEAP"
#define NBINS        48

static heap_block_t* heap_first = NULL;
static heap_block_t* heap_end = NULL;    // the end marker: used, size 0
static heap_block_t* bins[NBINS];
static uint64_t bin_map;                 // bit i: bins[i] holds a block
static size_t heap_bytes;                // mapped so far
spinlock_t heap_lock = SPINLOCK_INIT;

static inline free_links_t* links(heap_block_t* b) {
    return (free_links_t*)((uintptr_t)b + HDR);
}
static inline heap_block_t* next_phys(heap_block_t* b) {
    return (heap_block_t*)((uintptr_t)b + HDR + b->size);
}
static inline int bin_of(size_t size) {        // floor(log2(size))
    int i = 63 - __builtin_clzll(size);
    return i < NBINS ? i : NBINS - 1;
}

static void bin_insert(heap_block_t* b) {
    int i = bin_of(b->size);
    free_links_t* l = links(b);
    l->prev = NULL;
    l->next = bins[i];
    if (bins[i]) links(bins[i])->prev = b;
    bins[i] = b;
    bin_map |= 1ULL << i;
    b->is_free = 1;
}

static void bin_remove(heap_block_t* b) {
    int i = bin_of(b->size);
    free_links_t* l = links(b);
    if (l->prev) links(l->prev)->next = l->next;
    else bins[i] = l->next;
    if (l->next) links(l->next)->prev = l->prev;
    if (!bins[i]) bin_map &= ~(1ULL << i);
    b->is_free = 0;
}

// Merge b with free neighbours and put the result on its list
static void release(heap_block_t* b) {
    heap_block_t* n = next_phys(b);
    if (n->is_free) {
        bin_remove(n);
        b->size += HDR + n->size;
        next_phys(b)->prev_phys = b;
    }
    heap_block_t* p = b->prev_phys;
    if (p && p->is_free) {
        bin_remove(p);
        p->size += HDR + b->size;
        next_phys(p)->prev_phys = p;
        b = p;
    }
    bin_insert(b);
}

// Cut b (already off its list) down to size; the rest goes back as free
static void split(heap_block_t* b, size_t size) {
    if (b->size < size + HDR + MIN_PAYLOAD) return;
    heap_block_t* rest = (heap_block_t*)((uintptr_t)b + HDR + size);
    rest->size = b->size - size - HDR;
    rest->is_free = 0;
    rest->magic = HEAP_MAGIC;
    rest->prev_phys = b;
    rest->reserved = 0;
    b->size = size;
    next_phys(rest)->prev_phys = rest;
    release(rest);
}

static heap_block_t* find_fit(size_t size) {
    // The list for this size may hold blocks smaller than asked: look through it
    int i = bin_of(size);
    for (heap_block_t* b = bins[i]; b; b = links(b)->next)
        if (b->size >= size) return b;
    // Any block on a higher list is big enough
    uint64_t higher = i + 1 < 64 ? bin_map & (~0ULL << (i + 1)) : 0;
    if (!higher) return NULL;
    return bins[__builtin_ctzll(higher)];
}

// Map bytes of fresh pages at at, never executable; returns how many got
// mapped (stage 41: out of kmalloc, which keeps its stage 40 size with
// kmalloc_pad after it)
PX_SIDE static size_t map_more(uint64_t at, size_t bytes) {
    for (size_t off = 0; off < bytes; off += PAGE_SIZE) {
        void* phys = pmm_alloc_page();
        if (!phys) {
            write_serial("[Heap] [ERROR] Out of memory growing the kernel heap\n");
            return off;                   // keep what was mapped
        }
        vmm_map_page(kernel_pml4, at + off, (uint64_t)phys, PTE_PRESENT | PTE_WRITE | pte_nx);
    }
    return bytes;
}

// Map more pages after the end marker; the old marker becomes a free block
static int grow(size_t need) {
    size_t bytes = need + 2 * HDR;
    if (bytes < HEAP_GROW_MIN) bytes = HEAP_GROW_MIN;
    bytes = (bytes + PAGE_SIZE - 1) & ~(size_t)(PAGE_SIZE - 1);
    bytes = map_more(KERNEL_HEAP_START + heap_bytes, bytes);
    if (bytes < 2 * HDR + MIN_PAYLOAD) return 0;   // (a page or two stays unused)
    heap_bytes += bytes;
    heap_block_t* b = heap_end;           // old end marker, now a free block
    heap_block_t* end = (heap_block_t*)(KERNEL_HEAP_START + heap_bytes - HDR);
    b->size = (uintptr_t)end - (uintptr_t)b - HDR;
    end->size = 0;
    end->is_free = 0;
    end->magic = HEAP_MAGIC;
    end->prev_phys = b;
    end->reserved = 0;
    heap_end = end;
    release(b);
    return 1;
}

void kheap_init() {
    for (uint64_t i = 0; i < KERNEL_HEAP_INITIAL_PAGES; i++) {
        void* phys = pmm_alloc_page();
        if (!phys) {
            write_serial("[Heap] [ERROR] Failed to allocate physical page for heap!\n");
            return;
        }
        vmm_map_page(kernel_pml4, KERNEL_HEAP_START + i * PAGE_SIZE, (uint64_t)phys, PTE_PRESENT | PTE_WRITE | pte_nx);
    }
    heap_bytes = KERNEL_HEAP_INITIAL_PAGES * PAGE_SIZE;
    heap_first = (heap_block_t*)KERNEL_HEAP_START;
    heap_end = (heap_block_t*)(KERNEL_HEAP_START + heap_bytes - HDR);
    heap_first->size = (uintptr_t)heap_end - (uintptr_t)heap_first - HDR;
    heap_first->is_free = 0;
    heap_first->magic = HEAP_MAGIC;
    heap_first->prev_phys = NULL;
    heap_first->reserved = 0;
    heap_end->size = 0;
    heap_end->is_free = 0;
    heap_end->magic = HEAP_MAGIC;
    heap_end->prev_phys = heap_first;
    heap_end->reserved = 0;
    bin_insert(heap_first);
    write_serial("[Heap] Initialized kernel heap allocator.\n");
}

static void* kmalloc_locked(size_t size) {
    if (size == 0) return NULL;
    size = (size + 15) & ~(size_t)15;
    if (size < MIN_PAYLOAD) size = MIN_PAYLOAD;
    heap_block_t* b = find_fit(size);
    if (!b) {
        if (!grow(size)) return NULL;
        b = find_fit(size);
        if (!b) return NULL;
    }
    bin_remove(b);
    split(b, size);
    return (void*)((uintptr_t)b + HDR);
}

static void kfree_locked(void* ptr) {
    heap_block_t* b = (heap_block_t*)((uintptr_t)ptr - HDR);
    if (b->magic != HEAP_MAGIC || b->is_free) {
        write_serial("[Heap] [ERROR] kfree of a bad or freed pointer\n");
        return;
    }
    release(b);
}

// Size classes: a request up to 16 KB is rounded up to one, and a freed
// block of exactly a class size goes back to the freeing core's cache (up to
// a limit per class) instead of the shared heap.
static const uint32_t class_size[SMP_HEAP_CLASSES] =
    { 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384 };
static const uint16_t class_keep[SMP_HEAP_CLASSES] =
    { 32, 32, 32, 32, 32, 32, 32, 16, 8, 8 };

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
    heap_block_t* block = (heap_block_t*)((uintptr_t)ptr - HDR);
    if (smp_percpu_ready) {
        int cls = size_class(block->size);
        if (cls >= 0 && class_size[cls] == block->size) {
            uint64_t fl = heap_irq_off();
            struct cpu* c = this_cpu();
            if (c->heap_cache_n[cls] < class_keep[cls]) {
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

PX_PAD(kmalloc_pad, 240)
