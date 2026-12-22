// harden.c - Stage 41, Guard Hop: the CPU's own defences, on by default.
//
//  - NX and W^X. EFER.NXE goes on, and every page gets the rights it needs
//    and no more: kernel code is read+execute, kernel constants read only,
//    kernel data, the direct map of all memory, the heap and device memory
//    are never executable. The direct-map copy of the kernel's code and
//    constants is read only too, so the code cannot be rewritten through it.
//    Programs get the same split (sched/elf.c, mm/uvm.c): no page is both
//    writable and executable. CR0.WP makes the kernel obey read-only pages.
//  - SMEP: the kernel never runs code from a program's pages.
//  - SMAP: the kernel may touch a program's pages only after it checked the
//    address (user_range_ok, copy_user_string open the window with stac);
//    interrupts, kernel threads and every other path run with it shut, and
//    the syscall entry shuts it (FMASK clears AC). Where the CPU has no SMAP
//    the stac/clac sites are turned into NOPs at boot (they would fault).
//
// All of it runs once at boot and is PX_COLD (px_cold.h), so the measured
// hot paths do not move.
#include <stdint.h>
#include "cpu.h"
#include "smp.h"
#include "mm.h"
#include "serial.h"
#include "px_cold.h"
#include "harden.h"
#include "random.h"

PX_BSS_LATE uint64_t pte_nx;          // PTE_NX when the CPU has NX, else 0
PX_BSS_LATE int smap_on, smep_on;

// Segment edges from linker.ld (virtual addresses in the -2 GB window)
extern char __kx_text[], __kx_text_end[], __kx_ro[], __kx_ro_end[];
extern char __kx_data[], __kx_data_end[], __kx_cold[], __kx_cold_end[];
// Addresses of every stac/clac site (HARDEN_STAC/HARDEN_CLAC)
extern const uint64_t __px_smap_sites[], __px_smap_sites_end[];

#define MSR_EFER 0xC0000080
#define EFER_NXE (1ULL << 11)
#define CR0_WP   (1ULL << 16)
#define CR4_SMEP (1ULL << 20)
#define CR4_SMAP (1ULL << 21)
#define KBASE    0xffffffff80000000ULL

// First core, before the kernel's own page tables: NX on (the new tables
// carry NX bits, which are reserved bits while EFER.NXE is off), and
// supervisor writes obey read-only pages.
// Stack protector (make KSSP=1, the default): functions with arrays on
// their stack check this word before they return. Set to a random value
// once at boot, below, before any protected function that is running now
// returns (harden_cpu_early itself is not protected; kmain never returns).
PX_BSS_LATE uint64_t __stack_chk_guard;

__attribute__((no_stack_protector, noreturn, used)) PX_COLD void __stack_chk_fail(void) {
    __asm__ volatile("cli");
    write_serial(PX_STR("[Guard] kernel stack smashed: a buffer overran into the return address, in the function returning to "));
    write_serial_hex((uint64_t)__builtin_return_address(0));
    write_serial(PX_STR("\n[Guard] System halted.\n"));
    for (;;) __asm__ volatile("hlt");
}

__attribute__((no_stack_protector)) PX_COLD void harden_cpu_early(void) {
    random_init();
    uint64_t g = random_u64();
    g &= ~0xFFULL;                    // a zero low byte stops string copies
    __stack_chk_guard = g;
    if (cpu_has(CPUF_NX)) {
        wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_NXE);
        pte_nx = PTE_NX;
    }
    uint64_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0 | CR0_WP) : "memory");
}

// Stage 50: where the kernel's pages really are, minus where our loader
// puts them (physical 1 MB): 0 unless Limine started the kernel (main.c)
PX_BSS_LATE3 uint64_t kernel_phys_delta;

// Rights for one 4 KB page of the first 2 MB of physical memory, where the
// kernel image sits. alias: the direct-map copy (never executable; code and
// constants read only). Under Limine the kernel is elsewhere: the first 2 MB
// of the direct map is then plain memory (and the direct-map copy of the
// kernel stays writable, only never executable).
PX_COLD static uint64_t low_page_rights(uint64_t phys, int alias) {
    if (alias && kernel_phys_delta) return PTE_PRESENT | PTE_WRITE;
    uint64_t v = KBASE + phys;
    int text = (v >= (uint64_t)__kx_text && v < (uint64_t)__kx_text_end) ||
               (v >= (uint64_t)__kx_cold && v < (uint64_t)__kx_cold_end);
    int ro = v >= (uint64_t)__kx_ro && v < (uint64_t)__kx_ro_end;
    if (alias) return (text || ro) ? PTE_PRESENT : PTE_PRESENT | PTE_WRITE;
    if (text) return PTE_PRESENT;                          // read + execute
    if (ro) return PTE_PRESENT | pte_nx;                   // read only
    return PTE_PRESENT | PTE_WRITE | pte_nx;               // data, low memory
}

// A page table for physical 0 - 2 MB with the rights above
PX_COLD static uint64_t low_table(int alias) {
    uint64_t* pt = (uint64_t*)((uint64_t)pmm_alloc_zeroed() + phys_mem_offset);
    for (uint64_t i = 0; i < 512; i++) {
        uint64_t a = i * PAGE_SIZE, v = KBASE + a;
        // the kernel window's kernel pages: where the loader put them
        uint64_t at = (!alias && v >= (uint64_t)__kx_text && v < (uint64_t)__kx_cold_end) ? a + kernel_phys_delta : a;
        pt[i] = at | low_page_rights(a, alias);
    }
    return ((uint64_t)pt - phys_mem_offset) | PTE_PRESENT | PTE_WRITE;
}

// The direct map (HHDM) and the kernel window, with rights. top: bytes of
// physical memory to map (rounded by the caller to the page size used).
PX_COLD void harden_map_kernel(uint64_t* pml4, uint64_t top) {
    const uint64_t RW = PTE_PRESENT | PTE_WRITE;
    // Direct map: 1 GB pages where the CPU has them, but the first GB in
    // 2 MB pages and its first 2 MB in 4 KB ones, so the kernel's own pages
    // can be read only there. The whole map is never executable: NX sits on
    // each leaf (table entries carry none, so walks keep masking ~0xFFF).
    uint64_t* pdpt = vmm_get_next_level(pml4, (HHDM_OFFSET >> 39) & 0x1FF, 1);
    uint64_t* pd0 = (uint64_t*)((uint64_t)pmm_alloc_zeroed() + phys_mem_offset);
    pd0[0] = low_table(1);
    for (uint64_t i = 1; i < 512; i++) pd0[i] = (i << 21) | RW | PTE_HUGE | pte_nx;
    pdpt[(HHDM_OFFSET >> 30) & 0x1FF] = ((uint64_t)pd0 - phys_mem_offset) | RW;
    for (uint64_t addr = 0x40000000ULL; addr < top; addr += 0x40000000ULL) {
        uint64_t v = HHDM_OFFSET + addr;
        if (cpu_has(CPUF_PAGE1G)) {
            uint64_t* p = vmm_get_next_level(pml4, (v >> 39) & 0x1FF, 1);
            p[(v >> 30) & 0x1FF] = addr | RW | PTE_HUGE | pte_nx;
        } else {
            for (uint64_t a = addr; a < addr + 0x40000000ULL && a < top; a += 0x200000)
                vmm_map_page(pml4, HHDM_OFFSET + a, a, RW | PTE_HUGE | pte_nx);
        }
    }

    // Kernel window (-2 GB): physical 0 - 2 GB in 2 MB pages, not executable,
    // except the first 2 MB, where each kernel segment gets its own rights.
    for (uint64_t addr = 0x200000; addr < 0x80000000ULL; addr += 0x200000)
        vmm_map_page(pml4, KBASE + addr, addr, RW | PTE_HUGE | pte_nx);
    uint64_t* kpdpt = vmm_get_next_level(pml4, (KBASE >> 39) & 0x1FF, 1);
    uint64_t* kpd = vmm_get_next_level(kpdpt, (KBASE >> 30) & 0x1FF, 1);
    kpd[0] = low_table(0);
}

// Turn the stac/clac sites into 3-byte NOPs (the CPU has no SMAP: they
// would fault). Kernel code is read only by now, so CR0.WP is lifted for the
// few writes; one core runs, interrupts are off.
PX_COLD static void smap_sites_to_nops(void) {
    uint64_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0 & ~CR0_WP) : "memory");
    for (const uint64_t* s = __px_smap_sites; s < __px_smap_sites_end; s++) {
        uint8_t* p = (uint8_t*)*s;
        p[0] = 0x0f; p[1] = 0x1f; p[2] = 0x00;            // nopl (%rax)
    }
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");   // serializing
}

// First core, after the heap and before the other cores start (they copy
// CR0, CR4 and EFER from it) and before the first program
// Double faults get a stack of their own (IST 1 in each CPU's TSS): a
// kernel stack that ran into its guard page (mm/kstack.c) cannot take the
// page fault on itself, and the CPU then needs somewhere to stand to report
// it. Found through GDTR and TR, so gdt.c stays as it was.
PX_COLD void harden_cpu_ist(int idx) {
    (void)idx;
    void* page = pmm_alloc_page();            // one page per core, never freed
    if (!page) return;
    struct __attribute__((packed)) { uint16_t lim; uint64_t base; } gdtr;
    uint16_t tr;
    __asm__ volatile("sgdt %0" : "=m"(gdtr));
    __asm__ volatile("str %0" : "=r"(tr));
    uint8_t* d = (uint8_t*)(gdtr.base + (tr & ~7));
    uint64_t base = (uint64_t)d[2] | ((uint64_t)d[3] << 8) | ((uint64_t)d[4] << 16) |
                    ((uint64_t)d[7] << 24) | ((uint64_t)*(uint32_t*)(d + 8) << 32);
    *(uint64_t*)(base + 36) = (uint64_t)page + phys_mem_offset + PAGE_SIZE;   // TSS ist1
}

PX_COLD void harden_seal(void) {
    {   // IDT gate 8 (double fault) runs on IST 1
        struct __attribute__((packed)) { uint16_t lim; uint64_t base; } idtr;
        __asm__ volatile("sidt %0" : "=m"(idtr));
        *(uint8_t*)(idtr.base + 8 * 16 + 4) = 1;
        harden_cpu_ist(0);
    }
    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    if (cpu_has(CPUF_SMEP)) { cr4 |= CR4_SMEP; smep_on = 1; }
    if (cpu_has(CPUF_SMAP)) { cr4 |= CR4_SMAP; smap_on = 1; }
    else smap_sites_to_nops();
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
    __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax", "memory");
    write_serial(PX_STR("[Guard] NX "));
    write_serial(pte_nx ? PX_STR("on") : PX_STR("missing"));
    write_serial(PX_STR(", SMEP "));
    write_serial(smep_on ? PX_STR("on") : PX_STR("missing"));
    write_serial(PX_STR(", SMAP "));
    write_serial(smap_on ? PX_STR("on") : PX_STR("missing (sites made NOPs)"));
    write_serial(PX_STR(", kernel code read only\n"));
}

// A page fault in the kernel on a present program page: SMAP or a write to
// a read-only page. Logged here so the caller's code stays as it was.
PX_COLD void harden_report_fault(uint64_t cr2, uint64_t err, uint64_t rip) {
    write_serial(PX_STR("[Guard] kernel touched program memory "));
    write_serial((err & 2) ? PX_STR("(write) ") : PX_STR("(read) "));
    write_serial(PX_STR("outside a checked window at "));
    write_serial_hex(cr2);
    write_serial(PX_STR(" from "));
    write_serial_hex(rip);
    write_serial("\n");
}
