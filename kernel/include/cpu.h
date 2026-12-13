#ifndef PROXIMA_CPU_H
#define PROXIMA_CPU_H
#include <stdint.h>

static inline uint64_t rdmsr(uint32_t msr) {
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((uint64_t)high << 32) | low;
}

static inline void wrmsr(uint32_t msr, uint64_t val) {
    uint32_t low = (uint32_t)val;
    uint32_t high = (uint32_t)(val >> 32);
    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(msr));
}

static inline void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

// What this CPU can do (arch/cpufeat.c). Filled once on the first core
// before anything else uses it; the other cores are the same model.
#define CPUF_X2APIC       (1u << 0)
#define CPUF_TSC_DEADLINE (1u << 1)
#define CPUF_PCID         (1u << 2)
#define CPUF_INVPCID      (1u << 3)
#define CPUF_PAGE1G       (1u << 4)
#define CPUF_XSAVE        (1u << 5)
#define CPUF_XSAVEOPT     (1u << 6)
#define CPUF_AVX          (1u << 7)
#define CPUF_ERMS         (1u << 8)
#define CPUF_FSRM         (1u << 9)
#define CPUF_INVTSC       (1u << 10)
#define CPUF_SMEP         (1u << 11)
#define CPUF_SMAP         (1u << 12)
#define CPUF_NX           (1u << 13)
extern uint32_t cpu_features;
static inline int cpu_has(uint32_t f) { return (cpu_features & f) != 0; }
void cpu_detect(void);
void cpu_print_features(void);   // one line on serial

#endif
