#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "spinlock.h"
#include "smp.h"
#include "lapic.h"
#include "px_cold.h"

// --- Physical Memory Manager (PMM) ---
uint64_t phys_mem_offset = BOOTLOADER_OFFSET;
static uint8_t* pmm_bitmap = NULL;
size_t pmm_total_pages = 0;           // pages up to the highest address in the map (vmm.c maps them all)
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
        // Device apertures can be far above RAM on accelerated UEFI machines.
        // Only pages that can ever enter the free list need bitmap entries.
        if (entry->type != LIMINE_MEMMAP_USABLE) continue;
        uint64_t end_addr = entry->base + entry->length;
        if (end_addr > max_addr) {
            max_addr = end_addr;
        }
    }
    
    pmm_total_pages = max_addr / PAGE_SIZE;
    // Whole 64-bit words, so the allocator can read it a word at a time; the
    // bits past the last page are set below and stay set (never handed out)
    pmm_bitmap_size = (pmm_total_pages + 63) / 64 * 8;
    
    const uint64_t reserved = 0x800000ULL;
    uint64_t bytes = (pmm_bitmap_size + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t bitmap_phys = 0;
    for (uint64_t i = 0; i < response->entry_count; i++) {
        struct limine_memmap_entry* entry = response->entries[i];
        // The bitmap is reached through the loader's window (first 2 GB) until
        // the HHDM is up, so it has to sit below 2 GB
        if (entry->type != LIMINE_MEMMAP_USABLE || entry->base >= 0x80000000ULL) continue;
        uint64_t base = entry->base < reserved ? reserved : entry->base;
        base = (base + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
        if (base + bytes <= 0x80000000ULL && base + bytes <= entry->base + entry->length) {
            bitmap_phys = base;
            entry->length -= base + bytes - entry->base;
            entry->base = base + bytes;
            break;
        }
    }
    
    if (bitmap_phys == 0) {
        write_serial("[PMM] [ERROR] Failed to allocate memory for PMM bitmap!\n");
        for (;;) __asm__ volatile ("cli; hlt");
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
    uint64_t reserve_pages = reserved / PAGE_SIZE;
    for (size_t p = 0; p < reserve_pages; p++) {
        if (!bitmap_test(p)) {
            bitmap_set(p);
            pmm_free_pages--;
        }
    }
    
    write_serial("[PMM] Initialized physical bitmap allocator.\n");
}

static size_t pmm_next_word = 0;   // bitmap word the next search starts at
spinlock_t pmm_lock = SPINLOCK_INIT;

// Take up to n free pages (pmm_lock held); returns how many, 0 when none
// is left. The bitmap is read a 64-bit word at a time, from where the last
// search stopped: a word of 64 taken pages is passed in one compare, and the
// free pages in a word are found with a bit scan, so a nearly full memory
// costs 1/64 of the old bit-by-bit walk (and no division per bit).
static __attribute__((always_inline)) inline int take_locked(uint64_t* out, int n) {
    uint64_t* w = (uint64_t*)pmm_bitmap;
    size_t words = pmm_bitmap_size / 8;
    size_t i = pmm_next_word;
    int got = 0;
    for (size_t k = 0; k < words; k++) {
        uint64_t v = w[i];
        if (v != ~0ULL) {
            do {
                int b = __builtin_ctzll(~v);
                v |= 1ULL << b;
                out[got++] = ((uint64_t)i * 64 + b) * PAGE_SIZE;
            } while (v != ~0ULL && got < n);
            w[i] = v;
            if (got == n) break;          // this word may have more: start here next time
        }
        if (++i == words) i = 0;
    }
    pmm_next_word = i;
    pmm_free_pages -= got;
    return got;
}

static __attribute__((always_inline)) inline void give_back_locked(size_t index) {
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

// Pages that other cores hand back when memory runs out (for `locks`)
PX_BSS uint64_t pmm_reclaims, pmm_reclaimed;

// The shared pool is empty, but up to SMP_PAGE_MAG + SMP_ZERO_MAG free pages
// can still sit with each core. First use this core's own zeroed stock;
// then ask every other core that holds some to give its pages back (it does
// so from smp_tlb_service, see pmm_drain_local) and wait for the answers, at
// most about 10 ms, so a core that keeps interrupts off longer is left out.
// Interrupts are off and no lock is held.
PX_COLD static void pmm_reclaim(struct cpu* me) {
    if (me->zero_mag_n) {
        while (me->zero_mag_n && me->page_mag_n < SMP_PAGE_MAG)
            me->page_mag[me->page_mag_n++] = me->zero_mag[--me->zero_mag_n];
        return;
    }
    uint64_t waiting = 0;
    for (int i = 0; i < cpu_count && i < SMP_MAX_CPUS && i < 64; i++) {
        struct cpu* c = &cpus[i];
        if (c == me || !c->online) continue;
        if (!c->page_mag_n && !c->zero_mag_n) continue;   // a hint only: that core owns them
        __atomic_fetch_or(&c->svc_req, SMP_SVC_DRAIN, __ATOMIC_RELEASE);
        lapic_send_ipi(c->lapic_id, LAPIC_RESCHED_VECTOR);
        waiting |= 1ULL << i;
    }
    if (!waiting) return;
    pmm_reclaims++;
    uint64_t limit = tsc_per_ms ? tsc_per_ms * 10 : 30000000ULL;
    uint64_t t0 = spin_rdtsc();
    while (waiting && spin_rdtsc() - t0 < limit) {
        for (int i = 0; i < 64; i++) {
            if ((waiting & (1ULL << i)) &&
                !(__atomic_load_n(&cpus[i].svc_req, __ATOMIC_ACQUIRE) & SMP_SVC_DRAIN))
                waiting &= ~(1ULL << i);
        }
        smp_tlb_service();   // another core may be waiting on this one too
        __asm__ volatile("pause");
    }
    spin_lock(&pmm_lock);
    uint64_t back = pmm_free_pages;
    me->page_mag_n = take_locked(me->page_mag, SMP_PAGE_BATCH);
    spin_unlock(&pmm_lock);
    write_serial(PX_STR("[PMM] Memory ran out: other cores gave back pages, now free "));
    write_serial_hex(back);
    write_serial(PX_STR(", given back in all "));
    write_serial_hex(pmm_reclaimed);
    write_serial(waiting ? PX_STR(" (a core did not answer)\n") : PX_STR("\n"));
}

// Give this core's cached free pages back to the shared pool, when another
// core asked (SMP_SVC_DRAIN). Returns 0 if pmm_lock stayed busy: the request
// then stays and is served on the next call.
PX_COLD int pmm_drain_local(void) {
    uint64_t fl = pmm_irq_off();
    struct cpu* c = this_cpu();
    // A bounded try: if this core itself holds pmm_lock (the request came in
    // through a wait loop inside such code), waiting for it would never end
    int tries = 0;
    while (__atomic_exchange_n(&pmm_lock.locked, 1, __ATOMIC_ACQUIRE)) {
        if (++tries == 4096) { pmm_irq_restore(fl); return 0; }
        __asm__ volatile("pause");
    }
    pmm_reclaimed += c->page_mag_n + c->zero_mag_n;
    while (c->page_mag_n) give_back_locked(c->page_mag[--c->page_mag_n] / PAGE_SIZE);
    while (c->zero_mag_n) give_back_locked(c->zero_mag[--c->zero_mag_n] / PAGE_SIZE);
    spin_unlock(&pmm_lock);
    pmm_irq_restore(fl);
    return 1;
}

// Fill this core's empty magazine with SMP_PAGE_BATCH pages from the shared
// pool; when the pool is empty, reclaim pages cached on other cores
static __attribute__((always_inline)) inline void pmm_refill(struct cpu* c) {
    spin_lock(&pmm_lock);
    c->page_mag_n = take_locked(c->page_mag, SMP_PAGE_BATCH);
    spin_unlock(&pmm_lock);
    if (__builtin_expect(c->page_mag_n == 0, 0)) pmm_reclaim(c);
}

// Each core keeps a small stack of free pages (a magazine). Taking or giving
// one is a local push or pop; only when the magazine runs empty or full does
// the core take pmm_lock, and then it moves SMP_PAGE_BATCH pages at once.
void* pmm_alloc_page() {
    if (smp_percpu_ready) {
        uint64_t fl = pmm_irq_off();
        struct cpu* c = this_cpu();
        if (c->page_mag_n == 0) pmm_refill(c);
        void* page = c->page_mag_n ? (void*)c->page_mag[--c->page_mag_n] : NULL;
        pmm_irq_restore(fl);
        return page;
    }
    uint64_t page = 0;
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    take_locked(&page, 1);
    spin_unlock_irqrestore(&pmm_lock, fl);
    return (void*)page;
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
#define PMM_PREZERO_MIN 1024    // free pages (4 MB) below which idle cores stop
__attribute__((always_inline)) inline int pmm_prezero_one(void) {
    if (!smp_percpu_ready) return 0;
    uint64_t fl = pmm_irq_off();
    struct cpu* c = this_cpu();
    // Stop when the stock is full, or when memory is short: the last pages
    // are kept for real requests (and pages pmm_reclaim just collected stay)
    if (c->zero_mag_n >= SMP_ZERO_MAG || pmm_free_pages < PMM_PREZERO_MIN) { pmm_irq_restore(fl); return 0; }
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

// Filler: pmm_alloc_page got smaller in stage 38 (refill and reclaim reworked). It keeps the code after it where stage 37 had it, as
// elf_loader_pad does (kernel/sched/elf.c, tools/kernel_layout.sh).
__attribute__((naked, used, section(".text.pmm_pad"))) static void pmm_pad(void) {
    __asm__ volatile(".fill 48, 1, 0xcc");
}

// Stage 68: pmm_total_page_count's copy for the desktop (gui/desk.c)
PX_LATE5 size_t pmm_total_late(void) { return pmm_usable_pages; }

// Stage 73: pmm_free_2m for the windows' pictures (sched/wnd.c), out of
// line with the cold code, so that pmm_free_2m stays inlined where it was
PX_LATE5 void pmm_free_2m_late(void* addr) {
    size_t c = (size_t)addr / (512 * PAGE_SIZE);
    if (c == 0 || c >= pmm_total_pages / 512) return;
    uint64_t* q = &((uint64_t*)pmm_bitmap)[c * 8];
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    for (int i = 0; i < 8; i++) q[i] = 0;
    pmm_free_pages += 512;
    if (pmm_2m_hint == (size_t)-1 || c > pmm_2m_hint) pmm_2m_hint = c;
    spin_unlock_irqrestore(&pmm_lock, fl);
}
