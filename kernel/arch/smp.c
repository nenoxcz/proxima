// SMP bring-up: find CPUs in the MADT, then wake each AP with INIT-SIPI-SIPI.
// The APs start in real mode at a low page we copy the trampoline below to,
// climb to long mode on the kernel's page tables, and land in ap_main().
#include <stdint.h>
#include <stddef.h>
#include "smp.h"
#include "harden.h"
#include "acpi.h"
#include "lapic.h"
#include "gdt.h"
#include "idt.h"
#include "mm.h"
#include "serial.h"
#include "cpu.h"
#include "kstring.h"
#include "limine.h"
#include "px_cold.h"
#include "syscall.h"
#include "sched.h"
#include "fcrypt.h"

struct cpu cpus[SMP_MAX_CPUS] __attribute__((aligned(64)));
int cpu_count = 1;
volatile int cpus_online = 1;

static uint8_t lapic_to_cpu[256];
static uint32_t lapic_timer_count = 0;

#define AP_STACK_SIZE 16384

// --- Trampoline -------------------------------------------------------------
// Position independent: real mode uses CS-relative addressing, and the base
// (CS << 4) is kept in EBX for the 32- and 64-bit parts. The BSP patches the
// GDTR base, both far-jump targets and the parameters before each start-up.
__asm__(
    ".section .rodata.ap_trampoline, \"a\"\n"
    ".balign 16\n"
    ".global ap_trampoline_start\n"
    "ap_trampoline_start:\n"
    ".code16\n"
    "    cli\n"
    "    cld\n"
    "    movw %cs, %ax\n"
    "    movw %ax, %ds\n"
    "    xorl %ebx, %ebx\n"
    "    movw %cs, %bx\n"
    "    shll $4, %ebx\n"
    "    lgdtl (tramp_gdtr - ap_trampoline_start)\n"
    "    movl %cr0, %eax\n"
    "    orl $1, %eax\n"
    "    movl %eax, %cr0\n"
    "    ljmpl *(tramp_pm32_ptr - ap_trampoline_start)\n"
    ".code32\n"
    "tramp_pm32:\n"
    "    movw $0x10, %ax\n"
    "    movw %ax, %ds\n"
    "    movw %ax, %es\n"
    "    movw %ax, %ss\n"
    "    movl %cr4, %eax\n"
    "    orl $0x20, %eax\n"                       // PAE
    "    movl %eax, %cr4\n"
    "    movl (tramp_cr3 - ap_trampoline_start)(%ebx), %eax\n"
    "    movl %eax, %cr3\n"
    "    movl $0xC0000080, %ecx\n"                // EFER
    "    rdmsr\n"
    "tramp_efer_or:\n"                           // immediate patched: LME, NXE with NX
    "    orl $0x100, %eax\n"                      // LME
    "    wrmsr\n"
    "    movl %cr0, %eax\n"
    "    orl $0x80000000, %eax\n"                 // PG
    "    movl %eax, %cr0\n"
    "    ljmpl *(tramp_lm64_ptr - ap_trampoline_start)(%ebx)\n"
    ".code64\n"
    "tramp_lm64:\n"
    "    movl %ebx, %ebx\n"
    "    xorl %eax, %eax\n"
    "    movw %ax, %ds\n"
    "    movw %ax, %es\n"
    "    movw %ax, %ss\n"
    "    movq (tramp_stack - ap_trampoline_start)(%rbx), %rsp\n"
    "    movq (tramp_cpu - ap_trampoline_start)(%rbx), %rdi\n"
    "    movq (tramp_entry - ap_trampoline_start)(%rbx), %rax\n"
    "    jmpq *%rax\n"
    ".balign 8\n"
    "tramp_gdt:\n"
    "    .quad 0\n"
    "    .quad 0x00CF9A000000FFFF\n"              // 0x08: 32-bit code
    "    .quad 0x00CF92000000FFFF\n"              // 0x10: 32-bit data
    "    .quad 0x00AF9A000000FFFF\n"              // 0x18: 64-bit code
    "tramp_gdtr:\n"
    "    .word 31\n"
    "    .long 0\n"                               // base, patched
    ".balign 4\n"
    "tramp_pm32_ptr:\n"
    "    .long 0\n"                               // offset, patched
    "    .word 0x08\n"
    ".balign 4\n"
    "tramp_lm64_ptr:\n"
    "    .long 0\n"                               // offset, patched
    "    .word 0x18\n"
    ".balign 8\n"
    "tramp_cr3:   .quad 0\n"
    "tramp_stack: .quad 0\n"
    "tramp_cpu:   .quad 0\n"
    "tramp_entry: .quad 0\n"
    ".global ap_trampoline_end\n"
    "ap_trampoline_end:\n"
    ".text\n"
);

extern const uint8_t ap_trampoline_start[], ap_trampoline_end[];
extern const uint8_t tramp_gdtr[], tramp_pm32_ptr[], tramp_lm64_ptr[];
extern const uint8_t tramp_pm32[], tramp_lm64[], tramp_gdt[];
extern const uint8_t tramp_cr3[], tramp_stack[], tramp_cpu[], tramp_entry[], tramp_efer_or[];

#define TOFF(sym) ((uint64_t)(sym) - (uint64_t)ap_trampoline_start)

// --- Per-CPU ------------------------------------------------------------------

#define MSR_EFER           0xC0000080
#define MSR_GS_BASE        0xC0000101
#define MSR_KERNEL_GS_BASE 0xC0000102

_Static_assert(__builtin_offsetof(struct cpu, syscall_stack) == CPU_OFF_SYSCALL_STACK, "gs:8");
_Static_assert(__builtin_offsetof(struct cpu, user_rsp) == CPU_OFF_USER_RSP, "gs:16");
_Static_assert(__builtin_offsetof(struct cpu, switch_from) == CPU_OFF_SWITCH_FROM, "gs:24");
_Static_assert(__builtin_offsetof(struct cpu, index) == CPU_OFF_INDEX, "gs:32");
_Static_assert(__builtin_offsetof(struct cpu, current_pid) == CPU_OFF_CURRENT_PID, "gs:72");

// Kernel GS = this CPU's entry, user GS = 0 (swapped on ring 3 entry/exit)
static void cpu_set_gs(struct cpu* c) {
    c->self = c;
    wrmsr(MSR_GS_BASE, (uint64_t)c);
    wrmsr(MSR_KERNEL_GS_BASE, 0);
}

// Control registers the APs copy from the boot CPU (SSE, NX, write protect)
static uint64_t bsp_cr0, bsp_cr4, bsp_efer;

void smp_early_init(void) {
    memset(&cpus[0], 0, sizeof(cpus[0]));
    cpus[0].index = 0;
    cpus[0].online = 1;
    cpu_set_gs(&cpus[0]);
    smp_percpu_ready = 1;
}

volatile int smp_percpu_ready = 0;

struct cpu* smp_this_cpu(void) {
    return this_cpu();
}

// The LAPIC timer fired: the armed shot is spent, so the scheduler must not
// count on it any more. In count mode (no TSC deadline) a shot can come a
// little before timer_deadline (the LAPIC and TSC rates are only measured),
// and pick_timer would then keep a deadline no interrupt is left for: an idle
// core with a sleeper never woke (stage 58). ~0 means the boot-time periodic
// timer, which keeps running until the scheduler first arms a shot.
void smp_timer_tick(void) {
    struct cpu* c = this_cpu();
    c->ticks++;
    if (c->timer_deadline != ~0ULL) c->timer_deadline = 0;
}

uint64_t tsc_per_ms = 0;
uint64_t tsc_boot = 0, tsc_ms_mult = 0, tsc_ns_mult = 0;
uint64_t time_page_phys = 0;
extern uint64_t timer_ticks;

static inline uint64_t rdtsc_now(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static void tsc_calibrate(void) {
    uint64_t t0 = rdtsc_now();
    pit_delay_us(10000);
    tsc_per_ms = (rdtsc_now() - t0) / 10;
    // Carry on from the PIT's count, so uptime never jumps
    uint64_t ms = timer_ticks * 54925 / 1000;
    tsc_boot = rdtsc_now() - ms * tsc_per_ms;
    tsc_ns_mult = (1000000ULL << 32) / tsc_per_ms;
    __atomic_store_n(&tsc_ms_mult, ~0ULL / tsc_per_ms, __ATOMIC_RELEASE);
    write_serial("[SMP] TSC per ms: "); write_serial_hex(tsc_per_ms); write_serial("\n");
    // Shared time page: programs read the clock from it with no system call
    void* tp = pmm_alloc_page();
    if (tp) {
        volatile uint64_t* t = (volatile uint64_t*)((uint64_t)tp + HHDM_OFFSET);
        memset((void*)t, 0, 4096);
        t[0] = tsc_boot; t[1] = tsc_ms_mult; t[2] = tsc_per_ms; t[3] = tsc_ns_mult;
        __atomic_store_n(&time_page_phys, (uint64_t)tp, __ATOMIC_RELEASE);
    }
}

// Fire this core's timer once, after the given number of TSC cycles
void smp_timer_oneshot(uint64_t tsc_from_now) {
    if (cpu_has(CPUF_TSC_DEADLINE)) {
        struct cpu* c = this_cpu();
        if (!tsc_from_now) { if (c->lvt_deadline) lapic_timer_deadline(0); else lapic_timer_stop(); return; }
        if (!c->lvt_deadline) { lapic_timer_deadline_mode(); c->lvt_deadline = 1; }
        uint32_t lo, hi;
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        lapic_timer_deadline((((uint64_t)hi << 32) | lo) + tsc_from_now);
        return;
    }
    if (!tsc_from_now || !tsc_per_ms || !lapic_timer_count) { lapic_timer_stop(); return; }
    // lapic_timer_count counts per (1000 / SMP_TIMER_HZ) ms
    uint64_t count = tsc_from_now * lapic_timer_count / (tsc_per_ms * (1000 / SMP_TIMER_HZ));
    if (count == 0) count = 1;
    if (count > 0xFFFFFFFFULL) count = 0xFFFFFFFFULL;
    lapic_timer_oneshot((uint32_t)count);
}

uint32_t smp_timer_period_ms(struct cpu* c) {
    return c->timer_mode == SMP_TIMER_SLOW ? SMP_SLOW_MS : 1000 / SMP_TIMER_HZ;
}

void smp_kick(int cpu) {
    struct cpu* c = &cpus[cpu];
    if (!c->online || c == this_cpu()) return;
    // A locked exchange, so that what the caller stored before (an inbox
    // entry, a wake flag) is seen by the target before it can clear `kicked`
    // and miss both the store and this IPI
    if (__atomic_exchange_n(&c->kicked, 1, __ATOMIC_SEQ_CST)) return;
    // Still in idle poll: it sees `kicked` by itself (see idle_poll)
    if (__atomic_load_n(&c->polling, __ATOMIC_SEQ_CST)) return;
    lapic_send_ipi(c->lapic_id, LAPIC_RESCHED_VECTOR);
}

static inline void reload_cr3(void) {
    __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" : : : "rax", "memory");
}

// What another core asked of this one (cpu.svc_req), out of line so that the
// check below stays a load and a branch in every caller
PX_LATE static void smp_serve_late(struct cpu* c, uint32_t req) {
    if ((req & SMP_SVC_DRAIN) && !pmm_drain_local()) req &= ~SMP_SVC_DRAIN;
    if (req & SMP_SVC_CREW) {        // stage 61: another core's save or read wants help
        __atomic_fetch_and(&c->svc_req, ~SMP_SVC_CREW, __ATOMIC_ACQ_REL);
        req &= ~SMP_SVC_CREW;
        fcrypt_crew_help();
    }
    if (req & SMP_SVC_TLB) {
        reload_cr3();
        c->tlb_flushes++;
    }
    __atomic_fetch_and(&c->svc_req, ~req, __ATOMIC_RELEASE);   // only what was done
}
// stage 68: core 0 also types the keys the desktop sent (gui/desk.c)
// (through a pointer that gui/desk.c sets, so the build's call graph for the
// typing code stays as stage 67 had it)
PX_BSS_LATE13 void (*volatile smp_desk_hook)(void);
PX_LATE5 static void smp_serve_late5(struct cpu* c, uint32_t req) {
    if (req & SMP_SVC_DESK) {
        __atomic_fetch_and(&c->svc_req, ~SMP_SVC_DESK, __ATOMIC_ACQ_REL);
        req &= ~SMP_SVC_DESK;
        void (*h)(void) = smp_desk_hook;
        if (h) h();
    }
    if (req) smp_serve_late(c, req);
}
// stage 61: the body is smp_serve_late (.pxl_text); this stub keeps the old size here
PX_COLD static void smp_serve(struct cpu* c, uint32_t req) {
    PX_FILL(55);
    smp_serve_late5(c, req);
}

void smp_tlb_service(void) {
    struct cpu* c = this_cpu();
    uint32_t req = __atomic_load_n(&c->svc_req, __ATOMIC_ACQUIRE);
    if (__builtin_expect(req != 0, 0)) smp_serve(c, req);
}

void smp_tlb_shootdown(uint64_t cr3) {
    struct cpu* me = this_cpu();
    reload_cr3();
    __atomic_thread_fence(__ATOMIC_SEQ_CST);   // tables changed before we look
    uint64_t waiting = 0;
    for (int i = 0; i < cpu_count && i < SMP_MAX_CPUS; i++) {
        struct cpu* c = &cpus[i];
        if (c == me || !c->online) continue;
        if ((__atomic_load_n(&c->live_cr3, __ATOMIC_ACQUIRE) & ~0xFFFULL) != cr3) continue;
        __atomic_fetch_or(&c->svc_req, SMP_SVC_TLB, __ATOMIC_RELEASE);
        lapic_send_ipi(c->lapic_id, LAPIC_RESCHED_VECTOR);
        waiting |= 1ULL << i;
    }
    while (waiting) {
        for (int i = 0; i < 64; i++) {
            if (!(waiting & (1ULL << i))) continue;
            if (!(__atomic_load_n(&cpus[i].svc_req, __ATOMIC_ACQUIRE) & SMP_SVC_TLB)) waiting &= ~(1ULL << i);
        }
        smp_tlb_service();             // someone may be waiting on us too
        __asm__ volatile("pause");
    }
}

uint64_t smp_ap_mask(void) {
    uint64_t mask = 0;
    for (int i = 1; i < cpu_count && i < 64; i++) {
        if (cpus[i].online) mask |= 1ULL << i;
    }
    return mask;
}

// TSC sync. Some machines (and QEMU) start each AP's TSC from zero when it
// wakes, so the same moment reads differently on each core. The kernel keeps
// time and sleep deadlines in TSC cycles and programs move between cores, so
// each AP asks the boot CPU for its TSC and sets its own to match. A core
// already within 10 us is left alone (real machines are usually in step).
static volatile int tsc_sync_req = 0;
static volatile uint64_t tsc_sync_val = 0;
static volatile int64_t tsc_skew[SMP_MAX_CPUS];

static void ap_sync_tsc(int index) {
    __atomic_store_n(&tsc_sync_req, index, __ATOMIC_RELEASE);
    uint64_t v;
    while (!(v = __atomic_load_n(&tsc_sync_val, __ATOMIC_ACQUIRE))) __asm__ volatile("pause");
    int64_t skew = (int64_t)(rdtsc_now() - v);
    tsc_skew[index] = skew;
    int64_t limit = (int64_t)(tsc_per_ms / 100);
    if (skew > limit || skew < -limit) wrmsr(0x10, v);   // IA32_TIME_STAMP_COUNTER
    __atomic_store_n(&tsc_sync_val, 0, __ATOMIC_RELEASE);
}

// Boot CPU side: wait up to ms for core index to come online, answering its
// TSC request on the way
static void bsp_wait_ap(int index, int ms) {
    struct cpu* c = &cpus[index];
    uint64_t end = rdtsc_now() + (uint64_t)ms * (tsc_per_ms ? tsc_per_ms : 1000000);
    while (!__atomic_load_n(&c->online, __ATOMIC_ACQUIRE) && rdtsc_now() < end) {
        if (__atomic_load_n(&tsc_sync_req, __ATOMIC_ACQUIRE) == index) {
            tsc_sync_req = 0;
            __atomic_store_n(&tsc_sync_val, rdtsc_now(), __ATOMIC_RELEASE);
        }
        __asm__ volatile("pause");
    }
}

// Idle poll: when work runs out on a core, it spins (with interrupts on)
// for IDLE_POLL_US before it halts. Cond-variable and mutex hand-offs
// between threads mostly land in that window. While it polls, `polling` is
// set and smp_kick sends no IPI: the core sees `kicked` itself and enters
// the scheduler with a software interrupt. An IPI costs the sender an APIC
// write and the target an interrupt, and in a VM both are slow exits.
// Linux's haltpoll does much the same for guests.
//
// The hand-over is Dekker style: smp_kick sets kicked, then reads polling;
// the poller clears polling, then reads kicked (all sequentially consistent).
// So either the kicker sends the IPI or the poller sees the kick, or both.
#define IDLE_POLL_US 50

static inline uint64_t poll_tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static void idle_poll(struct cpu* me) {
    if (!tsc_per_ms) return;
    uint64_t win = tsc_per_ms * IDLE_POLL_US / 1000;
    __asm__ volatile("sti");
    for (;;) {
        __atomic_exchange_n(&me->polling, 1, __ATOMIC_SEQ_CST);
        int kicked = 0;
        while (poll_tsc() - me->idle_since < win) {
            if (__atomic_load_n(&me->kicked, __ATOMIC_ACQUIRE)) { kicked = 1; break; }
            __asm__ volatile("pause");
        }
        __atomic_exchange_n(&me->polling, 0, __ATOMIC_SEQ_CST);
        if (!kicked && !__atomic_load_n(&me->kicked, __ATOMIC_SEQ_CST)) return;   // time is up: halt
        // Woken while polling: run the scheduler here. It comes back to this
        // spot when the core is idle again, with a new idle_since.
        me->idle_poll_hits++;
        __asm__ volatile("int %0" : : "i"(SCHED_YIELD_VECTOR) : "memory");
    }
}

static void ap_main(uint64_t index) __attribute__((noreturn, used));
static void ap_main(uint64_t index) {
    struct cpu* me = &cpus[index];
    __asm__ volatile("mov %0, %%cr0" : : "r"(bsp_cr0) : "memory");
    __asm__ volatile("mov %0, %%cr4" : : "r"(bsp_cr4) : "memory");
    wrmsr(MSR_EFER, bsp_efer);
    fpu_cpu_init(0);   // XCR0 is per core
    gdt_init_cpu((int)index, ((uint64_t)me->stack + AP_STACK_SIZE) & ~0xFULL);
    cpu_set_gs(me);
    idt_load();
    syscall_init();   // syscall MSRs are per CPU
    harden_cpu_ist((int)index);
    ap_sync_tsc((int)index);
    lapic_enable();
    lapic_timer_start(lapic_timer_count);
    me->lvt_deadline = 0;
    me->timer_deadline = ~0ULL;   // periodic until the scheduler arms it once
    __atomic_store_n(&me->online, 1, __ATOMIC_RELEASE);
    __atomic_add_fetch(&cpus_online, 1, __ATOMIC_SEQ_CST);
    // Idle loop. The scheduler runs programs on this core from the timer
    // interrupt and comes back here when it has nothing to run.
    for (;;) {
        // Idle Hop: zero spare pages first, one at a time, then sleep
        if (pmm_prezero_one()) { __asm__ volatile("sti; nop"); continue; }
        idle_poll(me);
        __asm__ volatile("sti; hlt");
    }
}

// A free page below 1 MB for the trampoline. pmm_init reserves the first
// 8 MB, so a page still marked usable here is never handed out later.
static uint64_t find_trampoline_page(struct limine_memmap_response* mm) {
    for (uint64_t i = 0; i < mm->entry_count; i++) {
        struct limine_memmap_entry* e = mm->entries[i];
        if (e->type != LIMINE_MEMMAP_USABLE) continue;
        uint64_t start = (e->base + 0xFFF) & ~0xFFFULL;
        if (start < 0x1000) start = 0x1000;
        uint64_t end = e->base + e->length;
        if (end > 0x100000) end = 0x100000;
        if (start + 0x1000 <= end) return start;
    }
    return 0;
}

static struct limine_memmap_response* smp_memmap = NULL;
void smp_set_memmap(struct limine_memmap_response* mm) { smp_memmap = mm; }

void smp_init(uint64_t rsdp_phys) {
    memset(&cpus[1], 0, sizeof(cpus) - sizeof(cpus[0]));
    __asm__ volatile("mov %%cr0, %0" : "=r"(bsp_cr0));
    __asm__ volatile("mov %%cr4, %0" : "=r"(bsp_cr4));
    bsp_efer = rdmsr(MSR_EFER);
    tsc_calibrate();

    if (!acpi_init(rsdp_phys)) {
        write_serial("[SMP] No MADT; running on one CPU\n");
        return;
    }

    lapic_map(acpi_madt.lapic_phys);
    lapic_enable();
    uint32_t bsp_id = lapic_id();
    lapic_timer_count = lapic_calibrate_timer() * 100 / SMP_TIMER_HZ; // calibrated over 10 ms
    write_serial("[SMP] LAPIC timer counts per 10ms: "); write_serial_hex(lapic_timer_count); write_serial("\n");
    write_serial(lapic_timer_selftest(0, tsc_per_ms) ? "[SMP] Timer one-shot: works\n" : "[SMP] Timer one-shot: NO interrupt\n");
    if (cpu_has(CPUF_TSC_DEADLINE)) {
        if (lapic_timer_selftest(1, tsc_per_ms)) write_serial("[SMP] Timer TSC deadline: works, using it\n");
        else { cpu_features &= ~CPUF_TSC_DEADLINE; write_serial("[SMP] Timer TSC deadline: NO interrupt, using counts\n"); }
    }
    write_serial(lapic_x2 ? "[SMP] APIC mode: x2APIC (MSR)\n" : "[SMP] APIC mode: xAPIC (memory)\n");

    // CPU 0 is the boot CPU; the rest follow MADT order
    cpus[0].lapic_id = bsp_id;
    lapic_to_cpu[bsp_id & 0xFF] = 0;
    cpu_count = 1;
    for (int i = 0; i < acpi_madt.cpu_count && cpu_count < SMP_MAX_CPUS; i++) {
        uint32_t id = acpi_madt.lapic_ids[i];
        if (id == bsp_id) continue;
        cpus[cpu_count].index = cpu_count;
        cpus[cpu_count].lapic_id = id;
        lapic_to_cpu[id & 0xFF] = (uint8_t)cpu_count;
        cpu_count++;
    }

    if (cpu_count == 1) {
        write_serial("[SMP] Single CPU machine\n");
        return;
    }

    uint64_t page = smp_memmap ? find_trampoline_page(smp_memmap) : 0;
    uint64_t cr3_phys = (uint64_t)kernel_pml4 - HHDM_OFFSET;
    if (page == 0 || cr3_phys >= 0x100000000ULL) {
        write_serial("[SMP] No trampoline page or CR3 above 4GB; APs left asleep\n");
        return;
    }

    // Identity-map the first 2 MB so the trampoline survives turning paging on
    uint64_t saved_low = kernel_pml4[0];
    vmm_map_page(kernel_pml4, 0, 0, PTE_PRESENT | PTE_WRITE | PTE_HUGE);

    uint8_t* tramp = (uint8_t*)(page + HHDM_OFFSET);
    memcpy(tramp, ap_trampoline_start, (size_t)(ap_trampoline_end - ap_trampoline_start));
    *(uint32_t*)(tramp + TOFF(tramp_gdtr) + 2) = (uint32_t)(page + TOFF(tramp_gdt));
    *(uint32_t*)(tramp + TOFF(tramp_pm32_ptr)) = (uint32_t)(page + TOFF(tramp_pm32));
    *(uint32_t*)(tramp + TOFF(tramp_lm64_ptr)) = (uint32_t)(page + TOFF(tramp_lm64));
    *(uint64_t*)(tramp + TOFF(tramp_cr3)) = cr3_phys;
    *(uint32_t*)(tramp + TOFF(tramp_efer_or) + 1) = (uint32_t)(0x100 | (bsp_efer & 0x800));   // + NXE
    *(uint64_t*)(tramp + TOFF(tramp_entry)) = (uint64_t)ap_main;

    write_serial("[SMP] Trampoline at "); write_serial_hex(page); write_serial("\n");

    for (int i = 1; i < cpu_count; i++) {
        struct cpu* c = &cpus[i];
        c->stack = kmalloc(AP_STACK_SIZE);
        if (!c->stack) break;
        *(uint64_t*)(tramp + TOFF(tramp_stack)) = ((uint64_t)c->stack + AP_STACK_SIZE) & ~0xFULL;
        *(uint64_t*)(tramp + TOFF(tramp_cpu)) = (uint64_t)i;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);

        lapic_send_init(c->lapic_id);
        pit_delay_us(10000);
        for (int tries = 0; tries < 2 && !c->online; tries++) {
            lapic_send_startup(c->lapic_id, (uint8_t)(page >> 12));
            bsp_wait_ap(i, 100);
        }
        write_serial(c->online ? "[SMP] CPU online, LAPIC id " : "[SMP] CPU did not start, LAPIC id ");
        write_serial_hex(c->lapic_id);
        if (c->online) { write_serial(", TSC was off by "); write_serial_hex((uint64_t)tsc_skew[i]); }
        write_serial("\n");
    }

    // Drop the identity map again; nothing below 2 MB runs any more
    kernel_pml4[0] = saved_low;
    __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" : : : "rax", "memory");

    write_serial("[SMP] CPUs online: "); write_serial_hex(cpus_online);
    write_serial(" of "); write_serial_hex(cpu_count); write_serial("\n");
}

// Filler: smp_tlb_shootdown and smp_tlb_service got smaller in stage 38 (the service work moved to smp_serve). It keeps the code after it where stage 37 had it, as
// elf_loader_pad does (kernel/sched/elf.c, tools/kernel_layout.sh).
__attribute__((naked, used, section(".text.smp_pad"))) static void smp_pad(void) {
    __asm__ volatile(".fill 0, 1, 0xcc");
}
