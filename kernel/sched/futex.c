// futex.c - sleep on a word in user memory until another thread changes it
//
// Waiters sit in one small table, keyed by the address space (CR3) and the
// user address. Every waiter clears its wake flag before it looks at the
// word, so a wake that lands between the look and the sleep is not lost
// (sched_wait returns at once when the flag is already set).
#include <stdint.h>
#include "futex.h"
#include "sched.h"
#include "spinlock.h"
#include "syscall.h"

#define FUTEX_SLOTS 128
static struct { process_t* p; uint64_t mm, addr; } slot[FUTEX_SLOTS];
static spinlock_t futex_lock;
uint64_t futex_waits, futex_wakes;

int user_range_ok(uint64_t addr, uint64_t len, int write);

long futex_wait(uint64_t addr, uint32_t expected, uint32_t timeout_ms) {
    process_t* p = current_process;
    if (!p || (addr & 3) || !user_range_ok(addr, 4, 0)) return -PX_EINVAL;
    uint64_t mm = p->cr3;
    __atomic_store_n(&p->wake_flag, 0, __ATOMIC_RELEASE);
    uint64_t fl = spin_lock_irqsave(&futex_lock);
    if (__atomic_load_n((volatile uint32_t*)addr, __ATOMIC_ACQUIRE) != expected) {
        spin_unlock_irqrestore(&futex_lock, fl);
        return -PX_EAGAIN;
    }
    int s = -1;
    for (int i = 0; i < FUTEX_SLOTS; i++) if (!slot[i].p) { s = i; break; }
    if (s < 0) { spin_unlock_irqrestore(&futex_lock, fl); return -PX_EFULL; }
    slot[s].p = p; slot[s].mm = mm; slot[s].addr = addr;
    futex_waits++;
    spin_unlock_irqrestore(&futex_lock, fl);

    uint64_t start = sched_now_ms();
    sched_wait(timeout_ms ? timeout_ms : 0xFFFFFFFFu);

    fl = spin_lock_irqsave(&futex_lock);
    int still = slot[s].p == p && slot[s].addr == addr && slot[s].mm == mm;
    if (still) slot[s].p = 0;                 // not woken through the futex
    spin_unlock_irqrestore(&futex_lock, fl);
    if (still && timeout_ms && sched_now_ms() - start >= timeout_ms) return -PX_ETIMEDOUT;
    return 0;                                 // woken (or early: callers check the word again)
}

long futex_wake(uint64_t addr, uint32_t count) {
    process_t* p = current_process;
    if (!p || (addr & 3)) return -PX_EINVAL;
    uint64_t mm = p->cr3;
    long n = 0;
    uint64_t fl = spin_lock_irqsave(&futex_lock);
    for (int i = 0; i < FUTEX_SLOTS && (uint32_t)n < count; i++) {
        if (!slot[i].p || slot[i].mm != mm || slot[i].addr != addr) continue;
        process_t* w = slot[i].p;
        slot[i].p = 0;
        sched_wake(w);
        n++;
    }
    futex_wakes += (uint64_t)n;
    spin_unlock_irqrestore(&futex_lock, fl);
    return n;
}

void futex_forget(process_t* p) {
    uint64_t fl = spin_lock_irqsave(&futex_lock);
    for (int i = 0; i < FUTEX_SLOTS; i++) if (slot[i].p == p) slot[i].p = 0;
    spin_unlock_irqrestore(&futex_lock, fl);
}
