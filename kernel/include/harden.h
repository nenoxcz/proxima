#ifndef PROXIMA_HARDEN_H
#define PROXIMA_HARDEN_H
#include <stdint.h>

// Stage 41 hardware defences (arch/harden.c)
extern uint64_t pte_nx;          // PTE_NX when the CPU has NX, else 0
extern int smap_on, smep_on;
extern uint64_t kernel_phys_delta;   // stage 50: 0, or where Limine put the kernel minus physical 1 MB
void harden_cpu_early(void);                    // before vmm_init
void harden_map_kernel(uint64_t* pml4, uint64_t top);   // from vmm_init
void harden_seal(void);                         // after the heap, before the other cores
void harden_report_fault(uint64_t cr2, uint64_t err, uint64_t rip);
void harden_cpu_ist(int idx);                   // each core: double-fault stack

// SMAP window: stac lets the kernel touch program pages, clac shuts it.
// Each site is listed in .rodata.px_smap; on a CPU without SMAP the boot
// turns them into 3-byte NOPs (harden_seal).
#define HARDEN_SITE(bytes) "661: .byte " bytes "\n\t" \
    ".pushsection .rodata.px_smap,\"a\"\n\t.balign 8\n\t.quad 661b\n\t.popsection\n\t"
#define HARDEN_STAC_ASM HARDEN_SITE("0x0f,0x01,0xcb")
#define HARDEN_CLAC_ASM HARDEN_SITE("0x0f,0x01,0xca")
static inline __attribute__((always_inline)) void harden_stac(void) {
    __asm__ volatile(HARDEN_STAC_ASM ::: "memory");
}
static inline __attribute__((always_inline)) void harden_clac(void) {
    __asm__ volatile(HARDEN_CLAC_ASM ::: "memory");
}

#endif
