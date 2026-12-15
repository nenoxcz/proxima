#ifndef PROXIMA_HAILMARY_H
#define PROXIMA_HAILMARY_H
#include <stdint.h>

// Hail Mary: adaptive core squeezing (nenoxcz's idea, 2026-12-12).
//
// Every new program is thrown a whole core first ("Hail Mary"). The kernel
// then measures how much CPU each program actually wants and keeps adjusting:
// programs that keep their core busy stay on a core of their own, programs
// that mostly sleep get squeezed together onto shared cores, and the freed
// cores go to whoever needs them. Core 0 runs programs too, but it also
// takes the interrupts and keeps the books, so it is handed out last.
//
// Pure functions, no locks or globals, unit-tested on the host
// (tests/hailmary_test.c). Core counts and masks come from Tablely's planner
// (sched_share_cpus / sched_pick_cpus in sched_plan.h).

#define HM_HEAVY_ON   60   // demand % at which a program earns its own core
#define HM_HEAVY_OFF  40   // demand % below which it loses it again
#define HM_NEW_DEMAND 100  // a new program starts out assumed CPU-bound
#define HM_NEW_THREAD 50   // a new thread of a running program: shares until measured
#define HM_KEEP_CORE  10   // a program with its own core keeps it unless a rival wants this much more

typedef struct {
    uint32_t demand;    // in: smoothed demand, 0..100 (% of one core it wants)
    uint8_t  heavy;     // in/out: currently treated as CPU-bound
    uint8_t  dedicated; // in/out: has a core of its own
    uint64_t mask;      // in: cores it held, out: cores it may run on
} hm_task_t;

typedef struct {
    uint64_t shared_mask; // in/out: cores of the shared group
    uint64_t spawn_mask;  // out: where a program started before the next plan runs
    uint64_t late_mask;   // in: cores given out last (core 0, which takes the interrupts)
} hm_state_t;

// Smooth a new sample into the running demand (half old, half new)
uint32_t hailmary_smooth(uint32_t old_demand, uint32_t sample);

// Fast up, slow down: a sample above the running demand is taken in full
// (a thread that just got busy is believed at once and gets a core within
// one window), a lower one is smoothed (so a short nap doesn't cost it)
uint32_t hailmary_rise(uint32_t old_demand, uint32_t sample);

// Demand in % from one measuring window: time alive and time spent asleep
uint32_t hailmary_sample(uint64_t alive_ms, uint64_t slept_ms);

// Plan cores for `n` tasks over the cores in `pool`. Returns the number of
// tasks that got a core of their own.
int hailmary_plan(uint64_t pool, hm_task_t* tasks, int n, hm_state_t* st);

#endif
