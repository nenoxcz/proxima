// Host test for kernel/sched/plan.c. Run: make test
#include <stdio.h>
#include <string.h>
#include "sched_plan.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void share(uint32_t total, const cpu_demand_t* d, int n, const uint32_t* want, int want_rc) {
    uint32_t got[8] = {0};
    int rc = sched_share_cpus(total, d, n, got);
    CHECK(rc == want_rc);
    if (rc == 0) for (int i = 0; i < n; i++) CHECK(got[i] == want[i]);
}

int main(void) {
    // Same cases as Tablely's test_share_cpus_weighted_with_minimums_and_caps
    { cpu_demand_t d[] = {{1,0,1},{1,0,1}}; uint32_t w[] = {5,5}; share(10, d, 2, w, 0); }
    { cpu_demand_t d[] = {{4,0,1},{1,0,1}}; uint32_t w[] = {5,5}; share(10, d, 2, w, 0); }
    { cpu_demand_t d[] = {{1,2,5},{1,0,1}}; uint32_t w[] = {2,8}; share(10, d, 2, w, 0); }
    { cpu_demand_t d[] = {{1,1,1},{1,1,1}}; uint32_t w[] = {1,1}; share(3, d, 2, w, 0); }
    { cpu_demand_t d[] = {{1,0,1},{1,0,1}}; share(1, d, 2, NULL, -1); }
    // Weight 3 vs 1 over 8 cores
    { cpu_demand_t d[] = {{1,0,3},{1,0,1}}; uint32_t w[] = {6,2}; share(8, d, 2, w, 0); }

    // Picking: keep held cores, fill from lowest free
    {
        uint32_t counts[] = {2, 3};
        uint64_t cur[] = {0x0C /*cores 2,3*/, 0};
        uint64_t out[2];
        sched_pick_cpus(0xFE /*cores 1-7, core 0 reserved*/, counts, cur, out, 2);
        CHECK(out[0] == 0x0C);
        CHECK(out[1] == 0x32); // cores 1,4,5
        CHECK((out[0] & out[1]) == 0);
    }
    {
        uint32_t counts[] = {1};
        uint64_t cur[] = {0xF0};
        uint64_t out[1];
        sched_pick_cpus(0xFF, counts, cur, out, 1); // shrink keeps lowest held core
        CHECK(out[0] == 0x10);
    }

    // Late cores (core 0) are handed out only once the others are taken
    {
        uint32_t counts[] = {1, 1, 1, 1};
        uint64_t out[4];
        sched_pick_cpus_late(0x0F, 0x01, counts, NULL, out, 4);
        CHECK(out[0] == 0x02 && out[1] == 0x04 && out[2] == 0x08 && out[3] == 0x01);
    }
    {
        uint32_t counts[] = {3};
        uint64_t out[1];
        sched_pick_cpus_late(0x0F, 0x01, counts, NULL, out, 1);
        CHECK(out[0] == 0x0E);
        counts[0] = 4;
        sched_pick_cpus_late(0x0F, 0x01, counts, NULL, out, 1);
        CHECK(out[0] == 0x0F);
    }
    {
        uint32_t counts[] = {1};
        uint64_t cur[] = {0x01};    // already on core 0: keeps it (warm cache)
        uint64_t out[1];
        sched_pick_cpus_late(0x0F, 0x01, counts, cur, out, 1);
        CHECK(out[0] == 0x01);
    }

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("sched_plan: all tests passed\n");
    return 0;
}
