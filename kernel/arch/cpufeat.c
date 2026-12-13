// cpufeat.c - reads CPUID once so the rest of the kernel can pick the
// fastest way the CPU offers (x2APIC, TSC deadline timer, PCID, XSAVEOPT)
// and fall back on older CPUs and emulators.
#include "cpu.h"
#include "serial.h"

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
    if (max >= 7) {
        cpuid(7, 0, r);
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
        "xsave", "xsaveopt", "avx", "erms", "fsrm", "invariant-tsc", "smep", "smap", "nx" };
    write_serial("[CPU] features:");
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
        if (cpu_features & (1u << i)) { write_serial(" "); write_serial(names[i]); }
    write_serial("\n");
}
