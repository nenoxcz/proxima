#ifndef PROXIMA_FUTEX_H
#define PROXIMA_FUTEX_H
#include <stdint.h>
struct process;

// Futex Hop: a program sleeps on a 32-bit word in its own memory and another
// thread of it wakes it. The kernel keeps nothing per word, only the list of
// who sleeps where; the fast path (no one waiting) never enters the kernel.
long futex_wait(uint64_t addr, uint32_t expected, uint32_t timeout_ms);
long futex_wake(uint64_t addr, uint32_t count);
void futex_forget(struct process* p);     // p is being freed
extern uint64_t futex_waits, futex_wakes; // counters for `locks`
#endif
