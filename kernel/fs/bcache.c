// Rabbit Hop: lock-free sector cache (Local Hop for file system metadata)
//
// An insert-only open-addressing table. A core that misses claims a slot by
// swapping its key from 0 to lba+1, reads the sector with interrupts off and
// publishes the data pointer with a release store. Any other core that finds
// the key either sees the data or waits the few microseconds the read takes.
// Nothing is ever removed, because nothing on the disk ever changes.
#include <stdint.h>
#include <stddef.h>
#include "bcache.h"
#include "ahci.h"
#include "mm.h"
#include "spinlock.h"

#define BC_SLOTS   4096            // power of two, twice BC_MAX
#define BC_MAX     2048            // 1 MB of sectors at most
#define BC_FAILED  ((uint8_t*)1)

static uint64_t bc_key[BC_SLOTS];
static uint8_t* bc_data[BC_SLOTS];
static uint8_t* bc_pages[BC_MAX / 8];
static uint32_t bc_used;
static uint64_t bc_hits, bc_misses;

static uint8_t* new_sector(void) {
    uint32_t n = __atomic_fetch_add(&bc_used, 1, __ATOMIC_RELAXED);
    if (n >= BC_MAX) return NULL;
    uint8_t** pp = &bc_pages[n / 8];
    uint8_t* page = __atomic_load_n(pp, __ATOMIC_ACQUIRE);
    if (!page) {
        void* phys = pmm_alloc_page();
        if (!phys) return NULL;
        uint8_t* fresh = (uint8_t*)((uint64_t)phys + HHDM_OFFSET);
        uint8_t* expect = NULL;
        if (__atomic_compare_exchange_n(pp, &expect, fresh, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            page = fresh;
        } else {
            pmm_free_page(phys);
            page = expect;
        }
    }
    return page + (n % 8) * 512;
}

const uint8_t* bcache_sector(uint64_t lba) {
    uint64_t key = lba + 1;
    uint32_t i = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 52) & (BC_SLOTS - 1);
    for (int probe = 0; probe < BC_SLOTS; probe++, i = (i + 1) & (BC_SLOTS - 1)) {
        uint64_t k = __atomic_load_n(&bc_key[i], __ATOMIC_ACQUIRE);
        if (k == key) {
            uint8_t* d;
            while (!(d = __atomic_load_n(&bc_data[i], __ATOMIC_ACQUIRE)))
                __asm__ volatile("pause");
            if (d == BC_FAILED) return NULL;
            __atomic_add_fetch(&bc_hits, 1, __ATOMIC_RELAXED);
            return d;
        }
        if (k != 0) continue;
        if (__atomic_load_n(&bc_used, __ATOMIC_RELAXED) >= BC_MAX) return NULL;
        uint64_t zero = 0;
        if (!__atomic_compare_exchange_n(&bc_key[i], &zero, key, 0,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            // Someone took this slot first: look at it again
            i = (i - 1) & (BC_SLOTS - 1);
            probe--;
            continue;
        }
        // Ours: fill it with interrupts off, so nobody waits on a preempted
        // owner
        uint64_t fl = irq_save();
        uint8_t* d = new_sector();
        if (!d || !ahci_read(lba, 1, (uint16_t*)d)) d = BC_FAILED;
        __atomic_store_n(&bc_data[i], d, __ATOMIC_RELEASE);
        irq_restore(fl);
        __atomic_add_fetch(&bc_misses, 1, __ATOMIC_RELAXED);
        return d == BC_FAILED ? NULL : d;
    }
    return NULL;
}

void bcache_stats(uint64_t* hits, uint64_t* misses, uint64_t* held) {
    *hits = __atomic_load_n(&bc_hits, __ATOMIC_RELAXED);
    *misses = __atomic_load_n(&bc_misses, __ATOMIC_RELAXED);
    uint32_t u = __atomic_load_n(&bc_used, __ATOMIC_RELAXED);
    *held = u > BC_MAX ? BC_MAX : u;
}
