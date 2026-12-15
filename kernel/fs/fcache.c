// Rabbit Hop: whole-file page cache (Zero-copy Hop)
//
// Insert-only, like the sector cache: the first core to want a file claims
// a slot with a compare-and-swap, reads the file into whole pages and
// publishes it. Readers take no lock. A write never changes a file's
// clusters (it writes new ones, see fat32.c), so a cached file never goes
// out of date; the cache stops taking files at FC_MAX_PAGES.
#include <stdint.h>
#include <stddef.h>
#include "fcache.h"
#include "fat32.h"
#include "mm.h"
#include "kstring.h"
#include "sched.h"
#include "smp.h"

#define FC_SLOTS     64
#define FC_MAX_PAGES 16384          // 64 MB
#define FC_FAILED    ((fcache_file_t*)1)

static uint64_t fc_key[FC_SLOTS];
static fcache_file_t* fc_file[FC_SLOTS];
static volatile uint8_t fc_sleepy[FC_SLOTS];   // its builder may sleep on the disk
static uint32_t fc_pages, fc_files;
static uint64_t fc_hits;
static fcache_file_t fc_empty;

static fcache_file_t* build(uint32_t cluster, uint32_t size) {
    uint32_t np = (size + 4095) / 4096;
    if (__atomic_add_fetch(&fc_pages, np, __ATOMIC_RELAXED) > FC_MAX_PAGES) return NULL;
    fcache_file_t* f = (fcache_file_t*)kmalloc(sizeof(fcache_file_t) + np * sizeof(uint64_t));
    if (!f) return NULL;
    f->cluster = cluster;
    f->size = size;
    f->npages = np;
    for (uint32_t i = 0; i < np; i++) {
        void* p = pmm_alloc_page();
        if (!p) {
            while (i--) pmm_free_page((void*)f->phys[i]);
            kfree(f);
            return NULL;
        }
        f->phys[i] = (uint64_t)p;
    }
    if (!fat32_read_pages(cluster, size, f->phys)) {
        for (uint32_t i = 0; i < np; i++) pmm_free_page((void*)f->phys[i]);
        kfree(f);
        return NULL;
    }
    __atomic_add_fetch(&fc_files, 1, __ATOMIC_RELAXED);
    return f;
}

// may_sleep: the caller is a program in a system call that holds no lock.
// Then its disk reads sleep (Disk Hop, ahci.c) while the core runs others,
// and it sleeps while another builder fills the same file. A caller that
// may not sleep never spins on a builder that sleeps: it gets NULL and reads
// the file itself, like when the cache is full.
const fcache_file_t* fcache_get_wait(uint32_t cluster, uint32_t size, int may_sleep) {
    if (size == 0) return &fc_empty;
    // A cluster that was freed and may hold another file now: never trust
    // a cached copy under its number (the caller reads the disk itself)
    if (fat32_cluster_stale(cluster)) return NULL;
    process_t* me = (may_sleep && smp_percpu_ready) ? current_process : NULL;
    uint64_t key = ((uint64_t)size << 32) | cluster;
    uint32_t i = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 58) & (FC_SLOTS - 1);
    for (int probe = 0; probe < FC_SLOTS; probe++, i = (i + 1) & (FC_SLOTS - 1)) {
        uint64_t k = __atomic_load_n(&fc_key[i], __ATOMIC_ACQUIRE);
        if (k == 0) {
            uint64_t zero = 0;
            if (!__atomic_compare_exchange_n(&fc_key[i], &zero, key, 0,
                                             __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                k = zero;   // someone else took it: look at what they put
            } else {
                if (me) {
                    __atomic_store_n(&fc_sleepy[i], 1, __ATOMIC_RELEASE);
                    me->kill_hold++;
                    me->disk_sleep = 1;
                }
                fcache_file_t* f = build(cluster, size);
                __atomic_store_n(&fc_file[i], f ? f : FC_FAILED, __ATOMIC_RELEASE);
                if (me) {
                    me->disk_sleep = 0;
                    me->kill_hold--;
                    sched_die_if_killed();   // killed while it read: leave now
                }
                return f;
            }
        }
        if (k != key) continue;
        fcache_file_t* f;
        while (!(f = __atomic_load_n(&fc_file[i], __ATOMIC_ACQUIRE))) {
            if (__atomic_load_n(&fc_sleepy[i], __ATOMIC_ACQUIRE)) {
                if (!me) return NULL;
                sched_wait(1);
            } else {
                __asm__ volatile("pause");
            }
        }
        if (f == FC_FAILED) return NULL;
        __atomic_add_fetch(&fc_hits, 1, __ATOMIC_RELAXED);
        return f;
    }
    return NULL;
}

const fcache_file_t* fcache_get(uint32_t cluster, uint32_t size) {
    return fcache_get_wait(cluster, size, 0);
}

uint32_t fcache_copy(const fcache_file_t* f, uint32_t off, void* dst, uint32_t len) {
    if (off >= f->size) return 0;
    if (len > f->size - off) len = f->size - off;
    uint8_t* d = (uint8_t*)dst;
    uint32_t done = 0;
    while (done < len) {
        uint32_t o = off + done;
        uint32_t in_page = 4096 - (o & 4095);
        uint32_t n = len - done < in_page ? len - done : in_page;
        memcpy(d + done, (const uint8_t*)(f->phys[o / 4096] + HHDM_OFFSET) + (o & 4095), n);
        done += n;
    }
    return done;
}

void fcache_stats(uint64_t* files, uint64_t* pages, uint64_t* hits) {
    *files = __atomic_load_n(&fc_files, __ATOMIC_RELAXED);
    uint32_t p = __atomic_load_n(&fc_pages, __ATOMIC_RELAXED);
    *pages = p > FC_MAX_PAGES ? FC_MAX_PAGES : p;
    *hits = __atomic_load_n(&fc_hits, __ATOMIC_RELAXED);
}
