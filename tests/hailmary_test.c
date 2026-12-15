// Host test for kernel/sched/hailmary.c. Run: make test
#include <stdio.h>
#include <string.h>
#include "hailmary.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static int bits(uint64_t v) { int c = 0; while (v) { v &= v - 1; c++; } return c; }

static void task(hm_task_t* t, uint32_t demand) { memset(t, 0, sizeof(*t)); t->demand = demand; }

int main(void) {
    const uint64_t pool3 = 0x0E; // cores 1-3, core 0 kept for the OS

    // Samples and smoothing
    CHECK(hailmary_sample(1000, 0) == 100);
    CHECK(hailmary_sample(1000, 900) == 10);
    CHECK(hailmary_sample(0, 0) == 0);
    CHECK(hailmary_sample(100, 500) == 0);
    CHECK(hailmary_smooth(100, 10) == 55);
    CHECK(hailmary_smooth(0, 200) == 50);
    CHECK(hailmary_rise(50, 100) == 100);   // got busy: believed at once
    CHECK(hailmary_rise(50, 200) == 100);
    CHECK(hailmary_rise(100, 10) == 55);    // napping: halfway down
    CHECK(hailmary_rise(60, 60) == 60);

    // No tasks: new programs may go anywhere
    { hm_state_t st = {0, 0, 0}; CHECK(hailmary_plan(pool3, NULL, 0, &st) == 0); CHECK(st.spawn_mask == pool3); }

    // Two busy programs and three sleepy ones: busy ones get a core each,
    // the sleepy ones share the last core
    {
        hm_task_t t[5]; hm_state_t st = {0, 0, 0};
        task(&t[0], 100); task(&t[1], 90); task(&t[2], 10); task(&t[3], 5); task(&t[4], 20);
        CHECK(hailmary_plan(pool3, t, 5, &st) == 2);
        CHECK(t[0].dedicated && t[1].dedicated && !t[2].dedicated);
        CHECK(bits(t[0].mask) == 1 && bits(t[1].mask) == 1);
        CHECK((t[0].mask & t[1].mask) == 0);
        CHECK(st.shared_mask == (pool3 & ~t[0].mask & ~t[1].mask));
        CHECK(t[2].mask == st.shared_mask && t[3].mask == st.shared_mask && t[4].mask == st.shared_mask);
        CHECK((st.shared_mask & 1) == 0); // never core 0

        // Next plan: same answer, same cores (no needless moves)
        uint64_t m0 = t[0].mask, m1 = t[1].mask;
        hailmary_plan(pool3, t, 5, &st);
        CHECK(t[0].mask == m0 && t[1].mask == m1);

        // The first one starts sleeping a lot: squeezed into the shared group,
        // which grows by the core it gave up
        t[0].demand = 30;
        CHECK(hailmary_plan(pool3, t, 5, &st) == 1);
        CHECK(!t[0].dedicated && t[1].dedicated && t[1].mask == m1);
        CHECK(bits(st.shared_mask) == 2);
        CHECK(t[0].mask == st.shared_mask);
    }

    // Four busy programs, three cores: the two hungriest get their own core,
    // the other two share the third
    {
        hm_task_t t[4]; hm_state_t st = {0, 0, 0};
        task(&t[0], 70); task(&t[1], 100); task(&t[2], 95); task(&t[3], 80);
        CHECK(hailmary_plan(pool3, t, 4, &st) == 2);
        CHECK(t[1].dedicated && t[2].dedicated && !t[0].dedicated && !t[3].dedicated);
        CHECK(bits(st.shared_mask) == 1);
    }

    // Three busy programs, three cores, nobody else: one core each
    {
        hm_task_t t[3]; hm_state_t st = {0, 0, 0};
        task(&t[0], 100); task(&t[1], 100); task(&t[2], 100);
        CHECK(hailmary_plan(pool3, t, 3, &st) == 3);
        CHECK((t[0].mask | t[1].mask | t[2].mask) == pool3);
        CHECK(st.shared_mask == 0);
        CHECK(st.spawn_mask == pool3); // nowhere idle, so a newcomer may land anywhere
    }

    // One busy program alone: its own core, two cores idle for newcomers
    {
        hm_task_t t[1]; hm_state_t st = {0, 0, 0};
        task(&t[0], 100);
        CHECK(hailmary_plan(pool3, t, 1, &st) == 1);
        CHECK(bits(t[0].mask) == 1);
        CHECK(st.spawn_mask == (pool3 & ~t[0].mask));
    }

    // Single core machine: everyone shares core 0
    {
        hm_task_t t[2]; hm_state_t st = {0, 0, 0};
        task(&t[0], 100); task(&t[1], 100);
        CHECK(hailmary_plan(0x1, t, 2, &st) == 0);
        CHECK(t[0].mask == 1 && t[1].mask == 1);
        hm_task_t one[1]; task(&one[0], 100);
        CHECK(hailmary_plan(0x1, one, 1, &st) == 1);
        CHECK(one[0].mask == 1);
    }

    // Hysteresis: 50% keeps whatever it was
    {
        hm_task_t t[2]; hm_state_t st = {0, 0, 0};
        task(&t[0], 50); t[0].heavy = 1;
        task(&t[1], 50); t[1].heavy = 0;
        hailmary_plan(pool3, t, 2, &st);
        CHECK(t[0].heavy == 1 && t[1].heavy == 0);
        CHECK(t[0].dedicated && !t[1].dedicated);
    }

    // A thread pool: three threads near 100% on three cores, so two get a
    // core each and one shares. Demand wobbling by a few points must not
    // move the cores around (each move costs the thread its warm cache).
    {
        hm_task_t t[4]; hm_state_t st = {0, 0, 0};
        task(&t[0], 96); task(&t[1], 97); task(&t[2], 98); task(&t[3], 5);
        CHECK(hailmary_plan(pool3, t, 4, &st) == 2);
        CHECK(t[1].dedicated && t[2].dedicated && !t[0].dedicated);
        uint64_t m1 = t[1].mask, m2 = t[2].mask;
        t[0].demand = 99; t[1].demand = 95; t[2].demand = 96;
        hailmary_plan(pool3, t, 4, &st);
        CHECK(t[1].dedicated && t[2].dedicated && !t[0].dedicated);
        CHECK(t[1].mask == m1 && t[2].mask == m2);
        // A real gap still wins the core
        t[0].demand = 100; t[1].demand = 70;
        hailmary_plan(pool3, t, 4, &st);
        CHECK(t[0].dedicated && t[2].dedicated && !t[1].dedicated);
        CHECK(t[2].mask == m2);
    }

    // All four cores, core 0 handed out last
    {
        const uint64_t pool4 = 0x0F;
        hm_task_t t[4]; hm_state_t st = {0, 0, 0x01};
        // Three busy programs: cores 1-3, a new one would go to core 0
        task(&t[0], 100); task(&t[1], 100); task(&t[2], 100);
        CHECK(hailmary_plan(pool4, t, 3, &st) == 3);
        CHECK(((t[0].mask | t[1].mask | t[2].mask) & 1) == 0);
        CHECK(st.spawn_mask == 0x01);
        // Four busy programs: one core each, core 0 included
        st = (hm_state_t){0, 0, 0x01};
        task(&t[0], 100); task(&t[1], 100); task(&t[2], 100); task(&t[3], 100);
        CHECK(hailmary_plan(pool4, t, 4, &st) == 4);
        CHECK((t[0].mask | t[1].mask | t[2].mask | t[3].mask) == pool4);
        // Two busy, two sleepy: the busy ones stay off core 0, the sleepy share the rest
        st = (hm_state_t){0, 0, 0x01};
        task(&t[0], 100); task(&t[1], 100); task(&t[2], 5); task(&t[3], 5);
        CHECK(hailmary_plan(pool4, t, 4, &st) == 2);
        CHECK(((t[0].mask | t[1].mask) & 1) == 0);
        CHECK(st.shared_mask == (pool4 & ~t[0].mask & ~t[1].mask));
        // One sleepy program alone: the shared group has every core (the
        // kernel homes on core 0 only when it has the fewest programs)
        st = (hm_state_t){0, 0, 0x01};
        task(&t[0], 5);
        hailmary_plan(pool4, t, 1, &st);
        CHECK(st.shared_mask == pool4 && (st.spawn_mask & 0x0E) == 0x0E);
    }

    if (failures) { printf("hailmary: %d failure(s)\n", failures); return 1; }
    printf("hailmary: all tests passed\n");
    return 0;
}
