// Core planning for the multicore scheduler.
// Ported to C from Tablely (nenoxcz/Tablely, tablely/planner.py:
// share_cpus and _pick_cpu_ids), by the same author. Integer weights replace
// floats because the kernel is built without SSE.
#include "sched_plan.h"

int sched_share_cpus(uint32_t total, const cpu_demand_t* demands, int n, uint32_t* counts) {
    uint64_t used = 0;
    for (int i = 0; i < n; i++) {
        counts[i] = demands[i].min;
        used += demands[i].min;
    }
    if (used > total) return -1;
    uint64_t spare = total - used;

    while (spare > 0) {
        int best = -1;
        for (int i = 0; i < n; i++) {
            uint32_t cap = demands[i].cap;
            if (cap != 0 && counts[i] >= cap) continue;
            if (best < 0) { best = i; continue; }
            uint64_t wi = demands[i].weight ? demands[i].weight : 1;
            uint64_t wb = demands[best].weight ? demands[best].weight : 1;
            // counts[i]/wi < counts[best]/wb, without division
            if ((uint64_t)counts[i] * wb < (uint64_t)counts[best] * wi) best = i;
        }
        if (best < 0) break; // everyone is at their cap; leave the rest idle
        counts[best]++;
        spare--;
    }
    return 0;
}

static uint32_t popcount64(uint64_t v) {
    uint32_t c = 0;
    while (v) { v &= v - 1; c++; }
    return c;
}

void sched_pick_cpus(uint64_t all_mask, const uint32_t* counts, const uint64_t* current,
                     uint64_t* out, int n) {
    sched_pick_cpus_late(all_mask, 0, counts, current, out, n);
}

void sched_pick_cpus_late(uint64_t all_mask, uint64_t late, const uint32_t* counts,
                          const uint64_t* current, uint64_t* out, int n) {
    uint64_t used = 0;
    // First pass: keep cores each demand already holds, lowest first.
    for (int i = 0; i < n; i++) {
        out[i] = 0;
        if (!current) continue;
        uint64_t keep = current[i] & all_mask & ~used;
        for (int cpu = 0; cpu < SCHED_MAX_CPUS && popcount64(out[i]) < counts[i]; cpu++) {
            uint64_t bit = 1ULL << cpu;
            if (keep & bit) out[i] |= bit;
        }
        used |= out[i];
    }
    // Second pass: fill the rest from the lowest free cores, the `late`
    // ones only once no other core is free.
    for (int i = 0; i < n; i++) {
        for (int round = 0; round < 2; round++) {
            uint64_t from = all_mask & (round ? late : ~late);
            for (int cpu = 0; cpu < SCHED_MAX_CPUS && popcount64(out[i]) < counts[i]; cpu++) {
                uint64_t bit = 1ULL << cpu;
                if ((from & bit) && !(used & bit)) {
                    out[i] |= bit;
                    used |= bit;
                }
            }
        }
    }
}
