#ifndef PROXIMA_SPINLOCK_H
#define PROXIMA_SPINLOCK_H
#include <stdint.h>

// Test-and-test-and-set spinlock. Use the irqsave pair when the same lock
// can also be taken from an interrupt handler on this CPU.
//
// Each lock counts how often it was taken and how often a core had to wait
// for it (and for how many TSC cycles), so `locks` in the terminal shows
// where cores get in each other's way. The counters are only written by
// the core that holds the lock, so they need no atomics.
typedef struct {
    volatile uint32_t locked;
    uint32_t pad;
    uint64_t acquired;     // times taken
    uint64_t contended;    // times a core found it busy and waited
    uint64_t wait_cycles;  // TSC cycles spent waiting, summed
} spinlock_t;

#define SPINLOCK_INIT { 0, 0, 0, 0, 0 }

static inline uint64_t spin_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline __attribute__((noinline)) void spin_lock_slow(spinlock_t* l) {
    uint64_t t0 = spin_rdtsc();
    do {
        while (__atomic_load_n(&l->locked, __ATOMIC_RELAXED)) {
            __asm__ volatile("pause");
        }
    } while (__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE));
    l->contended++;
    l->wait_cycles += spin_rdtsc() - t0;
}

static inline void spin_lock(spinlock_t* l) {
    if (__builtin_expect(__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE), 0)) {
        spin_lock_slow(l);
    }
    l->acquired++;
}

static inline void spin_unlock(spinlock_t* l) {
    __atomic_store_n(&l->locked, 0, __ATOMIC_RELEASE);
}

static inline uint64_t irq_save(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    if (flags & 0x200) __asm__ volatile("sti" : : : "memory");
}

static inline uint64_t spin_lock_irqsave(spinlock_t* l) {
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    spin_lock(l);
    return flags;
}

static inline void spin_unlock_irqrestore(spinlock_t* l, uint64_t flags) {
    spin_unlock(l);
    if (flags & 0x200) __asm__ volatile("sti" : : : "memory");
}

// lib/lockstat.c: the kernel's named locks, for `locks` in the terminal
typedef struct {
    const char* name;
    spinlock_t* lock;
} lockstat_entry_t;

int lockstat_list(const lockstat_entry_t** out);
void lockstat_reset(void);

#endif
