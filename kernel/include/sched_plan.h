#ifndef PROXIMA_SCHED_PLAN_H
#define PROXIMA_SCHED_PLAN_H
#include <stdint.h>

// Core planning for the multicore scheduler. Pure functions: no locks, no
// I/O, no globals, so they can be unit-tested on the host (tests/sched_plan_test.c).
// The rules come from Tablely's planner (nenoxcz/Tablely, tablely/planner.py).

#define SCHED_MAX_CPUS 64

typedef struct {
    uint32_t min;    // guaranteed cores
    uint32_t cap;    // most cores it can use, 0 = no cap
    uint32_t weight; // priority weight, at least 1
} cpu_demand_t;

// Split `total` cores among `n` demands, highest priority first.
// Everyone gets their minimum, then spare cores go one at a time to the
// demand with the fewest cores per unit of weight that is still below its cap
// (weighted max-min fairness). Ties favour earlier demands.
// Returns 0, or -1 when the minimums alone exceed `total`.
int sched_share_cpus(uint32_t total, const cpu_demand_t* demands, int n, uint32_t* counts);

// Turn core counts into core masks inside `all_mask`. Each demand keeps the
// cores it already holds in `current[i]` where it can (warm caches), then
// takes the lowest free cores. `current` may be NULL.
void sched_pick_cpus(uint64_t all_mask, const uint32_t* counts, const uint64_t* current,
                     uint64_t* out, int n);

// The same, but free cores in `late` are handed out only after every other
// free core (the kernel puts core 0 there: it also takes the interrupts)
void sched_pick_cpus_late(uint64_t all_mask, uint64_t late, const uint32_t* counts,
                          const uint64_t* current, uint64_t* out, int n);

#endif
