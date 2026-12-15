// Hail Mary: adaptive core squeezing. See hailmary.h for the idea.
#include "hailmary.h"
#include "sched_plan.h"

uint32_t hailmary_smooth(uint32_t old_demand, uint32_t sample) {
    if (sample > 100) sample = 100;
    return (old_demand + sample + 1) / 2;
}

uint32_t hailmary_rise(uint32_t old_demand, uint32_t sample) {
    if (sample > 100) sample = 100;
    return sample > old_demand ? sample : hailmary_smooth(old_demand, sample);
}

uint32_t hailmary_sample(uint64_t alive_ms, uint64_t slept_ms) {
    if (alive_ms == 0) return 0;
    if (slept_ms > alive_ms) slept_ms = alive_ms;
    return (uint32_t)((alive_ms - slept_ms) * 100 / alive_ms);
}

static uint32_t popcount64(uint64_t v) {
    uint32_t c = 0;
    while (v) { v &= v - 1; c++; }
    return c;
}

int hailmary_plan(uint64_t pool, hm_task_t* t, int n, hm_state_t* st) {
    if (n > SCHED_MAX_CPUS) n = SCHED_MAX_CPUS;
    uint32_t total = popcount64(pool);

    // 1. Heavy or light, with a gap between the two thresholds so a program
    //    hovering around 50% doesn't flip every second.
    int heavy = 0;
    for (int i = 0; i < n; i++) {
        t[i].heavy = t[i].heavy ? (t[i].demand >= HM_HEAVY_OFF) : (t[i].demand >= HM_HEAVY_ON);
        if (t[i].heavy) heavy++;
    }

    // 2. Rank heavy programs: most demand first, then lower index. A program
    //    that already has its own core counts HM_KEEP_CORE more, so threads
    //    that all want about 100% (a thread pool) don't swap cores at every
    //    plan as their demand wobbles by a point or two.
    int order[SCHED_MAX_CPUS];
    int h = 0;
    for (int i = 0; i < n; i++) if (t[i].heavy) order[h++] = i;
    for (int a = 1; a < h; a++) {
        int x = order[a], b = a - 1;
        uint32_t sx = t[x].demand + (t[x].dedicated ? HM_KEEP_CORE : 0);
        while (b >= 0) {
            int y = order[b];
            uint32_t sy = t[y].demand + (t[y].dedicated ? HM_KEEP_CORE : 0);
            int better = sx > sy;
            if (!better) break;
            order[b + 1] = y;
            b--;
        }
        order[b + 1] = x;
    }

    // 3. How many get a core of their own. Everyone else shares, and the
    //    shared group needs at least one core.
    int k = heavy < (int)total ? heavy : (int)total;
    if (k == (int)total && n - k > 0) k = (int)total - 1;
    if (k < 0) k = 0;
    int shared_members = n - k;

    // 4. Tablely: dedicated programs get exactly one core each (cap 1), the
    //    shared group takes every core left (no cap).
    cpu_demand_t demands[SCHED_MAX_CPUS + 1];
    uint64_t held[SCHED_MAX_CPUS + 1];
    uint32_t counts[SCHED_MAX_CPUS + 1];
    uint64_t out[SCHED_MAX_CPUS + 1];
    int groups = 0;
    for (int j = 0; j < k; j++) {
        hm_task_t* x = &t[order[j]];
        demands[groups].min = 1;
        demands[groups].cap = 1;
        demands[groups].weight = x->demand ? x->demand : 1;
        held[groups] = x->dedicated ? (x->mask & pool) : 0;
        groups++;
    }
    int shared_group = -1;
    if (shared_members > 0) {
        uint32_t w = 0;
        for (int i = 0; i < n; i++) {
            int own = 0;
            for (int j = 0; j < k; j++) if (order[j] == i) own = 1;
            if (!own) w += t[i].demand;
        }
        shared_group = groups;
        demands[groups].min = 1;
        demands[groups].cap = 0;
        demands[groups].weight = w ? w : 1;
        held[groups] = st->shared_mask & pool;
        groups++;
    }

    if (groups == 0 || total == 0 || sched_share_cpus(total, demands, groups, counts) != 0) {
        // Nothing to plan, or no cores: everyone may run anywhere in the pool
        for (int i = 0; i < n; i++) { t[i].mask = pool; t[i].dedicated = 0; }
        st->shared_mask = pool;
        st->spawn_mask = pool;
        return 0;
    }
    sched_pick_cpus_late(pool, st->late_mask, counts, held, out, groups);

    uint64_t own_union = 0;
    for (int i = 0; i < n; i++) t[i].dedicated = 0;
    for (int j = 0; j < k; j++) {
        hm_task_t* x = &t[order[j]];
        x->mask = out[j];
        x->dedicated = 1;
        own_union |= out[j];
    }
    st->shared_mask = shared_group >= 0 ? out[shared_group] : 0;
    for (int i = 0; i < n; i++) if (!t[i].dedicated) t[i].mask = st->shared_mask;

    // A new program goes to an idle core if there is one, else the shared group
    uint64_t idle = pool & ~own_union & ~st->shared_mask;
    if (idle & ~st->late_mask) idle &= ~st->late_mask;
    if (idle) st->spawn_mask = idle;
    else if (st->shared_mask) st->spawn_mask = st->shared_mask;
    else st->spawn_mask = pool;
    return k;
}
