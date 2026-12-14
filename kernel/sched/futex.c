// futex.c - sleep on a word in user memory until another thread changes it
//
// Waiters hang in 256 buckets, picked by a hash of the address space (CR3)
// and the user address. Each bucket has its own lock and a doubly linked
// list through the waiting process_t (fx_next/fx_prev), so a wake looks at
// only the waiters that share its bucket, and a wake with nobody waiting
// costs a hash and one load, with no lock. Waiters on different words
// rarely share a lock.
//
// The lock-free check works like Linux's: a waiter adds itself to the
// bucket's waiters count (a locked add, so a full barrier) before it reads
// the word, and a waker puts a full fence between its caller's store to the
// word and its read of the count. So either the waker sees the waiter, or
// the waiter sees the new word and does not sleep.
//
// Every waiter clears its wake flag before it looks at the word, so a wake
// that lands between the look and the sleep is not lost (sched_wait returns
// at once when the flag is already set).
#include <stdint.h>
#include "futex.h"
#include "sched.h"
#include "spinlock.h"
#include "syscall.h"

#define FUTEX_BUCKETS 256

static struct fx_bucket {
    spinlock_t lock;
    process_t* head;
    process_t* tail;
    volatile int waiters;       // in futex_wait on this bucket, linked or not yet
} bucket[FUTEX_BUCKETS];

uint64_t futex_waits, futex_wakes;

int user_range_ok(uint64_t addr, uint64_t len, int write);

static inline unsigned fx_hash(uint64_t mm, uint64_t addr) {
    uint64_t h = (addr >> 2) ^ (mm >> 12) * 0x9E3779B97F4A7C15ull;
    h *= 0xBF58476D1CE4E5B9ull;
    return (unsigned)(h >> 56);               // top 8 bits: 0..255
}

// Both need the bucket's lock.
static void fx_link(struct fx_bucket* b, process_t* p) {
    p->fx_next = 0;
    p->fx_prev = b->tail;
    if (b->tail) b->tail->fx_next = p; else b->head = p;
    b->tail = p;
}

static void fx_unlink(struct fx_bucket* b, process_t* p) {
    if (p->fx_prev) p->fx_prev->fx_next = p->fx_next; else b->head = p->fx_next;
    if (p->fx_next) p->fx_next->fx_prev = p->fx_prev; else b->tail = p->fx_prev;
    p->fx_next = p->fx_prev = 0;
    __atomic_store_n(&p->fx_bucket, 0, __ATOMIC_RELEASE);
}

static void fx_uncount(process_t* p) {
    if (!p->fx_counted) return;
    __atomic_fetch_sub(&bucket[p->fx_counted - 1].waiters, 1, __ATOMIC_RELEASE);
    p->fx_counted = 0;
}

long futex_wait(uint64_t addr, uint32_t expected, uint32_t timeout_ms) {
    process_t* p = current_process;
    if (!p || (addr & 3) || !user_range_ok(addr, 4, 0)) return -PX_EINVAL;
    uint64_t mm = p->cr3;
    unsigned bi = fx_hash(mm, addr);
    struct fx_bucket* b = &bucket[bi];
    __atomic_store_n(&p->wake_flag, 0, __ATOMIC_RELEASE);
    __atomic_fetch_add(&b->waiters, 1, __ATOMIC_SEQ_CST);
    p->fx_counted = (int)bi + 1;
    uint64_t fl = spin_lock_irqsave(&b->lock);
    if (__atomic_load_n((volatile uint32_t*)addr, __ATOMIC_ACQUIRE) != expected) {
        spin_unlock_irqrestore(&b->lock, fl);
        fx_uncount(p);
        return -PX_EAGAIN;
    }
    p->fx_mm = mm; p->fx_addr = addr;
    p->fx_bucket = (int)bi + 1;
    fx_link(b, p);
    spin_unlock_irqrestore(&b->lock, fl);
    __atomic_fetch_add(&futex_waits, 1, __ATOMIC_RELAXED);

    uint64_t start = sched_now_ms();
    sched_wait(timeout_ms ? timeout_ms : 0xFFFFFFFFu);

    int still = 0;
    if (__atomic_load_n(&p->fx_bucket, __ATOMIC_ACQUIRE)) {
        fl = spin_lock_irqsave(&b->lock);
        if (p->fx_bucket) { fx_unlink(b, p); still = 1; }   // not woken through the futex
        spin_unlock_irqrestore(&b->lock, fl);
    }
    fx_uncount(p);
    if (still && timeout_ms && sched_now_ms() - start >= timeout_ms) return -PX_ETIMEDOUT;
    return 0;                                 // woken (or early: callers check the word again)
}

long futex_wake(uint64_t addr, uint32_t count) {
    process_t* p = current_process;
    if (!p || (addr & 3)) return -PX_EINVAL;
    uint64_t mm = p->cr3;
    struct fx_bucket* b = &bucket[fx_hash(mm, addr)];
    // Nobody waits in this bucket: no lock needed (see the top of the file).
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&b->waiters, __ATOMIC_RELAXED)) return 0;
    long n = 0;
    uint64_t fl = spin_lock_irqsave(&b->lock);
    process_t* w = b->head;
    while (w && (uint32_t)n < count) {
        process_t* next = w->fx_next;
        if (w->fx_mm == mm && w->fx_addr == addr) {
            fx_unlink(b, w);
            sched_wake(w);
            n++;
        }
        w = next;
    }
    spin_unlock_irqrestore(&b->lock, fl);
    if (n) __atomic_fetch_add(&futex_wakes, (uint64_t)n, __ATOMIC_RELAXED);
    return n;
}

// p is dead and off every core, so nothing else touches its fx_ fields.
void futex_forget(process_t* p) {
    fx_uncount(p);
    int bi = __atomic_load_n(&p->fx_bucket, __ATOMIC_ACQUIRE);
    if (!bi) return;
    struct fx_bucket* b = &bucket[bi - 1];
    uint64_t fl = spin_lock_irqsave(&b->lock);
    if (p->fx_bucket == bi) fx_unlink(b, p);
    spin_unlock_irqrestore(&b->lock, fl);
}
