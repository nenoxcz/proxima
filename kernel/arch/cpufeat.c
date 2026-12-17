// cpufeat.c - reads CPUID once so the rest of the kernel can pick the
// fastest way the CPU offers (x2APIC, TSC deadline timer, PCID, XSAVEOPT)
// and fall back on older CPUs and emulators.
#include "cpu.h"
#include "serial.h"
#include "px_cold.h"

uint32_t cpu_features;

void cpu_detect(void) {
    uint32_t r[4], f = 0;
    cpuid(0, 0, r);
    uint32_t max = r[0];
    cpuid(1, 0, r);
    if (r[2] & (1u << 21)) f |= CPUF_X2APIC;
    if (r[2] & (1u << 24)) f |= CPUF_TSC_DEADLINE;
    if (r[2] & (1u << 17)) f |= CPUF_PCID;
    if (r[2] & (1u << 26)) f |= CPUF_XSAVE;
    if ((r[2] & (1u << 28)) && (r[2] & (1u << 27))) f |= CPUF_AVX;  // 27: OS turned XSAVE on
    if (r[2] & (1u << 12)) f |= CPUF_FMA;
    if (max >= 7) {
        cpuid(7, 0, r);
        if (r[1] & (1u << 5))  f |= CPUF_AVX2;
        if (r[1] & (1u << 16)) f |= CPUF_AVX512;
        if (r[1] & (1u << 10)) f |= CPUF_INVPCID;
        if (r[1] & (1u << 9))  f |= CPUF_ERMS;
        if (r[1] & (1u << 7))  f |= CPUF_SMEP;
        if (r[1] & (1u << 20)) f |= CPUF_SMAP;
        if (r[3] & (1u << 4))  f |= CPUF_FSRM;
    }
    if (max >= 0xD && (f & CPUF_XSAVE)) {
        cpuid(0xD, 1, r);
        if (r[0] & 1) f |= CPUF_XSAVEOPT;
    }
    cpuid(0x80000000, 0, r);
    uint32_t emax = r[0];
    if (emax >= 0x80000001) {
        cpuid(0x80000001, 0, r);
        if (r[3] & (1u << 26)) f |= CPUF_PAGE1G;
        if (r[3] & (1u << 20)) f |= CPUF_NX;
    }
    if (emax >= 0x80000007) {
        cpuid(0x80000007, 0, r);
        if (r[3] & (1u << 8)) f |= CPUF_INVTSC;
    }
    cpu_features = f;
}

void cpu_print_features(void) {
    static const char* names[] = { "x2apic", "tsc-deadline", "pcid", "invpcid", "1g-pages",
        "xsave", "xsaveopt", "avx", "erms", "fsrm", "invariant-tsc", "smep", "smap", "nx",
        "avx2", "fma", "avx512f" };
    write_serial("[CPU] features:");
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
        if (cpu_features & (1u << i)) { write_serial(" "); write_serial(names[i]); }
    write_serial("\n");
}

// --- Vector Hop ---------------------------------------------------------------
uint64_t fpu_xcr0;
uint32_t fpu_area_size = 512;

static inline void xsetbv0(uint64_t v) {
    __asm__ volatile("xsetbv" : : "c"(0), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)) : "memory");
}

// 0 until first asked; in .bss.px so no other kernel variable moves
PX_BSS static int isa_level;

// The psABI levels, from CPUID and what XCR0 has on (a CPU with AVX the
// kernel did not turn on is below v3 for programs). Worked out the first
// time a program carrying a level note is loaded, and kept PX_COLD
// (see px_cold.h) so this feature moves no other kernel code.
PX_COLD int cpu_isa_level(void) {
    if (isa_level) return isa_level;
    uint32_t r[4], c1, b7 = 0, ce = 0;
    cpuid(0, 0, r);
    uint32_t max = r[0];
    cpuid(1, 0, r);
    c1 = r[2];
    if (max >= 7) { cpuid(7, 0, r); b7 = r[1]; }
    cpuid(0x80000000, 0, r);
    if (r[0] >= 0x80000001) { cpuid(0x80000001, 0, r); ce = r[2]; }
    int lvl = 1;
    const uint32_t v2c1 = (1u << 0) | (1u << 9) | (1u << 13) | (1u << 19) | (1u << 20) | (1u << 23);
    if ((c1 & v2c1) == v2c1 && (ce & 1)) lvl = 2;    // SSE3 SSSE3 CX16 SSE4.1/4.2 POPCNT LAHF
    const uint32_t v3c1 = (1u << 12) | (1u << 22) | (1u << 28) | (1u << 29);   // FMA MOVBE AVX F16C
    const uint32_t v3b7 = (1u << 3) | (1u << 5) | (1u << 8);                  // BMI1 AVX2 BMI2
    if (lvl == 2 && (c1 & v3c1) == v3c1 && (b7 & v3b7) == v3b7 && (ce & (1u << 5)) &&
        (fpu_xcr0 & 0x6) == 0x6)
        lvl = 3;                                                              // + LZCNT, YMM on
    const uint32_t v4b7 = (1u << 16) | (1u << 17) | (1u << 28) | (1u << 30) | (1u << 31);
    if (lvl == 3 && (b7 & v4b7) == v4b7 && (fpu_xcr0 & 0xE6) == 0xE6)
        lvl = 4;                                                              // AVX-512 F DQ CD BW VL
    isa_level = lvl;
    write_serial(PX_STR("[CPU] programs can use x86-64 level "));
    write_serial_hex((uint64_t)lvl);
    write_serial("\n");
    return lvl;
}

void fpu_cpu_init(int first) {
    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9) | (1ULL << 10);           // OSFXSR, OSXMMEXCPT: SSE for programs
    if (!first) {
        if (fpu_xcr0) cr4 |= 1ULL << 18;
        __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
        if (fpu_xcr0) xsetbv0(fpu_xcr0);
        return;
    }
    uint32_t r[4];
    cpuid(1, 0, r);
    int xsave = (r[2] >> 26) & 1, avx = (r[2] >> 28) & 1;
    if (!xsave) {
        __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
        return;
    }
    cr4 |= 1ULL << 18;                           // OSXSAVE
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
    cpuid(0xD, 0, r);
    uint64_t can = r[0] | ((uint64_t)r[3] << 32);
    uint64_t want = 0x3;                         // x87, SSE
    if (avx && (can & 0x4)) want |= 0x4;         // upper halves of YMM
    if ((want & 0x4) && cpu_has(CPUF_AVX512) && (can & 0xE0) == 0xE0)
        want |= 0xE0;                            // opmask, upper ZMM0-15, ZMM16-31
    for (;;) {
        xsetbv0(want);
        cpuid(0xD, 0, r);                        // EBX: size for what is on now
        if (r[1] <= FPU_AREA_MAX || want == 0x3) break;
        want &= ~0xE0ULL;                        // too big for the save area
        if (!(want & 0xE0)) want &= 0x7;
    }
    fpu_xcr0 = want;
    fpu_area_size = r[1];
    if (want & 0x4) cpu_features |= CPUF_AVX;
    else cpu_features &= ~(CPUF_AVX | CPUF_AVX2 | CPUF_FMA);
    if (!(want & 0xE0)) cpu_features &= ~CPUF_AVX512;
    write_serial("[CPU] vector state: xcr0 ");
    write_serial_hex(want);
    write_serial(" save area ");
    write_serial_hex(fpu_area_size);
    write_serial("\n");
}
