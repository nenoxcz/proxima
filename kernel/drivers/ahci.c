#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "pci.h"
#include "ahci.h"
#include "px_cold.h"
#include "spinlock.h"
#include "smp.h"
#include "sched.h"
#include "idt.h"

typedef volatile struct {
    uint32_t clb;
    uint32_t clbu;
    uint32_t fb;
    uint32_t fbu;
    uint32_t is;
    uint32_t ie;
    uint32_t cmd;
    uint32_t rsv0;
    uint32_t tfd;
    uint32_t sig;
    uint32_t ssts;
    uint32_t sctl;
    uint32_t serr;
    uint32_t sact;
    uint32_t ci;
    uint32_t sntf;
    uint32_t fbs;
    uint32_t rsv1[11];
    uint32_t vendor[4];
} HBA_port_t;

typedef volatile struct {
    uint32_t cap;
    uint32_t ghc;
    uint32_t is;
    uint32_t pi;
    uint32_t vs;
    uint32_t ccc_ctl;
    uint32_t ccc_pts;
    uint32_t em_loc;
    uint32_t em_ctl;
    uint32_t cap2;
    uint32_t bohc;
    uint8_t  rsv[116];
    uint8_t  vendor[96];
    HBA_port_t ports[32];
} HBA_mem_t;

#define SATA_SIG_ATA    0x00000101
#define HBA_PORT_IPM_ACTIVE  1
#define HBA_PORT_DET_PRESENT 3

typedef struct {
    uint8_t  cfl:5;
    uint8_t  a:1;
    uint8_t  w:1;
    uint8_t  p:1;
    uint8_t  r:1;
    uint8_t  c:1;
    uint8_t  c_clear:1;
    uint8_t  rsv0:1;
    uint8_t  pmp:4;
    uint16_t prdtl;
    volatile uint32_t prdbc;
    uint32_t ctba;
    uint32_t ctbau;
    uint32_t rsv1[4];
} HBA_cmd_header_t;

typedef struct {
    uint32_t dba;
    uint32_t dbau;
    uint32_t rsv0;
    uint32_t dbc:22;
    uint32_t rsv1:9;
    uint32_t i:1;
} HBA_prdt_entry_t;

typedef struct {
    uint8_t  cfis[64];
    uint8_t  acmd[16];
    uint8_t  rsv[48];
    HBA_prdt_entry_t prdt_entry[1];
} HBA_cmd_table_t;

typedef struct {
    uint8_t  fis_type;
    uint8_t  pmport:4;
    uint8_t  rsv0:3;
    uint8_t  c:1;
    uint8_t  command;
    uint8_t  features;
    uint8_t  lba0;
    uint8_t  lba1;
    uint8_t  lba2;
    uint8_t  device;
    uint8_t  lba3;
    uint8_t  lba4;
    uint8_t  lba5;
    uint8_t  featuresh;
    uint8_t  countl;
    uint8_t  counth;
    uint8_t  icc;
    uint8_t  control;
    uint8_t  rsv1[4];
} FIS_REG_H2D_t;

static HBA_mem_t* hba = NULL;
static int ahci_slots = 1;
static int ahci_ncq;                  // queued commands (NCQ) in use
static void ahci_identify(void);
static int may_sleep_now(void);

void stop_port(HBA_port_t* port) {
    port->cmd &= ~0x0001;
    port->cmd &= ~0x0010;
    while (1) {
        if (port->cmd & 0x8000) continue;
        if (port->cmd & 0x4000) continue;
        break;
    }
}

void start_port(HBA_port_t* port) {
    while (port->cmd & 0x8000);
    port->cmd |= 0x0010;
    port->cmd |= 0x0001;
}

void ahci_init() {
    pci_scan();
    if (!ahci_found) {
        write_serial("[AHCI] Initialization aborted: PCI scan failed.\n");
        return;
    }
    
    uint64_t bar5_phys = ahci_dev.bar5 & ~0xFULL;
    hba = (HBA_mem_t*)(bar5_phys + HHDM_OFFSET);
    
    write_serial("[AHCI] Paging map successful. HBA: ");
    write_serial_hex((uint64_t)hba);
    write_serial("\n");
    
    hba->ghc |= 0x80000000;
    
    HBA_port_t* port = &hba->ports[0];
    uint32_t ssts = port->ssts;
    uint8_t det = ssts & 0x0F;
    uint8_t ipm = (ssts >> 8) & 0x0F;
    
    if (det != HBA_PORT_DET_PRESENT || ipm != HBA_PORT_IPM_ACTIVE) {
        write_serial("[AHCI] Port 0 has no active device. SSTS: ");
        write_serial_hex(ssts);
        write_serial("\n");
        return;
    }
    
    if (port->sig != SATA_SIG_ATA) {
        write_serial("[AHCI] Port 0 device signature mismatch. SIG: ");
        write_serial_hex(port->sig);
        write_serial("\n");
        return;
    }
    
    write_serial("[AHCI] Active SATA Drive detected. Initializing buffers...\n");
    
    stop_port(port);
    
    void* cl_phys = pmm_alloc_page();
    void* cl_page = (void*)((uint64_t)cl_phys + HHDM_OFFSET);
    port->clb = (uint32_t)(uint64_t)cl_phys;
    port->clbu = (uint32_t)((uint64_t)cl_phys >> 32);
    
    void* fis_phys = pmm_alloc_page();
    void* fis_page = (void*)((uint64_t)fis_phys + HHDM_OFFSET);
    port->fb = (uint32_t)(uint64_t)fis_phys;
    port->fbu = (uint32_t)((uint64_t)fis_phys >> 32);
    
    uint8_t* cl_bytes = (uint8_t*)cl_page;
    for (int i = 0; i < 4096; i++) cl_bytes[i] = 0;
    
    uint8_t* fis_bytes = (uint8_t*)fis_page;
    for (int i = 0; i < 4096; i++) fis_bytes[i] = 0;
    uint64_t ct_phys = 0;
    
    // One command table per slot (AHCI_CT_BYTES each, several to a page), so
    // every core can have its own slot and issue commands without a shared lock
    HBA_cmd_header_t* cmd_hdr = (HBA_cmd_header_t*)cl_page;
    ahci_slots = (int)((hba->cap >> 8) & 0x1F) + 1;
    const int per_page = 4096 / AHCI_CT_BYTES;
    for (int i = 0; i < ahci_slots; i++) {
        if (i % per_page == 0) {
            ct_phys = (uint64_t)pmm_alloc_page();
            uint8_t* ct_bytes = (uint8_t*)(ct_phys + HHDM_OFFSET);
            for (int k = 0; k < 4096; k++) ct_bytes[k] = 0;
        }
        uint64_t t = ct_phys + (uint64_t)(i % per_page) * AHCI_CT_BYTES;
        cmd_hdr[i].ctba = (uint32_t)t;
        cmd_hdr[i].ctbau = (uint32_t)(t >> 32);
        cmd_hdr[i].prdtl = 1;
    }
    write_serial("[AHCI] Command slots: "); write_serial_hex((uint64_t)ahci_slots); write_serial("\n");
    
    start_port(port);
    ahci_identify();
    write_serial("[AHCI] Port 0 initialized.\n");
}

// Every command takes a free command slot from slot_busy (one bit a slot),
// so no core waits on another in software, and a program that sleeps while
// its command runs holds only its slot bit, no lock. ahci_lock is kept for
// `locks`: it counts commands.
spinlock_t ahci_lock = SPINLOCK_INIT;
static uint32_t slot_busy;

// Disk Hop: completion interrupts. The port raises one when a command ends
// (or fails). A big file read for a program (the file cache filling for
// read or map_file) sleeps on its slot instead of spinning when another
// program wants this core, so the core runs that one meanwhile; the handler
// (core 0) wakes it. Each sleep is
// capped at DISK_WAIT_CAP_MS, so a lost interrupt costs a short delay, never
// a hang. Everything else (sector cache fills, writes under the file system
// lock, the kernel's own reads) still polls, because something may spin on
// it with interrupts off.
#define DISK_WAIT_CAP_MS 2
static process_t* volatile slot_waiter[32];
static volatile int ahci_irq_ok;     // an interrupt has been seen working
static volatile int ahci_failed;     // task file error: the port stopped
int ahci_irq_line;
uint64_t ahci_irqs, ahci_sleeps;     // for `locks`

static int take_slot(void) {
    uint32_t all = ahci_slots >= 32 ? 0xFFFFFFFFu : (1u << ahci_slots) - 1;
    for (;;) {
        uint32_t busy = __atomic_load_n(&slot_busy, __ATOMIC_RELAXED);
        uint32_t free = ~busy & all;
        if (!free) { __asm__ volatile("pause"); continue; }
        int s = __builtin_ctz(free);
        if (__atomic_compare_exchange_n(&slot_busy, &busy, busy | (1u << s), 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return s;
    }
}

static void give_slot(int s) {
    __atomic_fetch_and(&slot_busy, ~(1u << s), __ATOMIC_RELEASE);
}

// (interrupt mitigation, below wait_slots)
PX_SIDE static void ie_first(void);

static int ahci_irq(void) {
    if (!hba || !(hba->is & 1)) return 0;     // not port 0 (the line may be shared)
    HBA_port_t* port = &hba->ports[0];
    // Clear until nothing is left: with queued commands another one can end
    // while we are here, and a status bit left set keeps the line high, so
    // the controller (behind the edge-triggered PIC) would never raise a
    // new edge and every later end would go unnoticed
    uint32_t is = 0;
    for (int k = 0; k < 16; k++) {
        uint32_t now = port->is;
        if (!now) break;
        port->is = now;                       // write 1 to clear
        is |= now;
    }
    hba->is = 1;
    if (port->is) { uint32_t now = port->is; port->is = now; is |= now; hba->is = 1; }
    __atomic_add_fetch(&ahci_irqs, 1, __ATOMIC_RELAXED);
    if (is & (1U << 30)) ahci_failed = 1;
    if (__builtin_expect(!ahci_irq_ok, 0)) ie_first();
    uint32_t busy = port->ci | port->sact;
    int woke = 0;
    for (int s = 0; s < ahci_slots; s++) {
        process_t* w = slot_waiter[s];
        if (!w || ((busy & (1U << s)) && !ahci_failed)) continue;
        if (__atomic_compare_exchange_n(&slot_waiter[s], &w, NULL, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            sched_wake(w);
            woke = 1;
        }
    }
    return woke;
}

// The interrupt line the firmware routed the controller to, then the port's
// end-of-command and error interrupts. Called once the PIC is set up.
void ahci_irq_enable(void) {
    if (!hba) return;
    uint32_t line = pci_read_config(ahci_dev.bus, ahci_dev.slot, ahci_dev.func, 0x3C) & 0xFF;
    if (line < 3 || line > 15 || line == 8 || line == 12) return;
    if (!idt_route_pic((int)line, ahci_irq)) return;
    ahci_irq_line = (int)line;
    HBA_port_t* port = &hba->ports[0];
    port->is = 0xFFFFFFFFu;
    hba->is = 0xFFFFFFFFu;
    port->ie = (1U << 0) | (1U << 3) | (1U << 30);   // D2H register FIS, set device bits (NCQ done), task file error
    hba->ghc |= 2;                            // interrupts on
    write_serial("[AHCI] Completion interrupts on line ");
    write_serial_hex(line);
    write_serial("\n");
}

// Fill slot's command header and table: READ/WRITE DMA EXT of count sectors,
// or with NCQ the queued READ/WRITE FPDMA (the slot is the tag), gathered
// from (or scattered to) nprd physical pieces, each an even number of bytes.
// Every slot's command table has room for AHCI_MAX_PRD pieces (AHCI_CT_BYTES:
// 128 of header, 16 per piece).
static void fill_slot(int slot, uint64_t lba, uint32_t count, const uint64_t* prd_phys,
                      const uint32_t* prd_bytes, int nprd, int write, uint8_t command) {
    HBA_port_t* port = &hba->ports[0];
    uint64_t cl_phys = ((uint64_t)port->clbu << 32) | port->clb;
    HBA_cmd_header_t* cmd_hdr = &((HBA_cmd_header_t*)(cl_phys + HHDM_OFFSET))[slot];
    cmd_hdr->cfl = sizeof(FIS_REG_H2D_t) / sizeof(uint32_t);
    cmd_hdr->w = write ? 1 : 0;
    cmd_hdr->prdtl = (uint16_t)nprd;
    cmd_hdr->prdbc = 0;

    uint64_t ctba = ((uint64_t)cmd_hdr->ctbau << 32) | cmd_hdr->ctba;
    HBA_cmd_table_t* cmd_tbl = (HBA_cmd_table_t*)(ctba + HHDM_OFFSET);
    for (int k = 0; k < nprd; k++) {
        cmd_tbl->prdt_entry[k].dba = (uint32_t)prd_phys[k];
        cmd_tbl->prdt_entry[k].dbau = (uint32_t)(prd_phys[k] >> 32);
        cmd_tbl->prdt_entry[k].rsv0 = 0;
        cmd_tbl->prdt_entry[k].dbc = prd_bytes[k] - 1;
        cmd_tbl->prdt_entry[k].i = 0;
    }

    FIS_REG_H2D_t* fis = (FIS_REG_H2D_t*)(cmd_tbl->cfis);
    uint8_t* fis_bytes = (uint8_t*)fis;
    for (size_t i = 0; i < sizeof(FIS_REG_H2D_t); i++) fis_bytes[i] = 0;
    fis->fis_type = 0x27;
    fis->c = 1;
    fis->lba0 = (uint8_t)lba;
    fis->lba1 = (uint8_t)(lba >> 8);
    fis->lba2 = (uint8_t)(lba >> 16);
    fis->device = 0x40;
    fis->lba3 = (uint8_t)(lba >> 24);
    fis->lba4 = (uint8_t)(lba >> 32);
    fis->lba5 = (uint8_t)(lba >> 40);
    if (command) {                        // anything else (IDENTIFY)
        fis->command = command;
        fis->device = 0;
    } else if (ahci_ncq) {
        fis->command = write ? 0x61 : 0x60;   // WRITE / READ FPDMA QUEUED
        fis->features = (uint8_t)count;       // the count moves to features
        fis->featuresh = (uint8_t)(count >> 8);
        fis->countl = (uint8_t)(slot << 3);   // the tag
    } else {
        fis->command = write ? 0x35 : 0x25;   // WRITE / READ DMA EXT
        fis->countl = (uint8_t)count;
        fis->counth = (uint8_t)(count >> 8);
    }
}

static void issue(int slot, int queued) {
    HBA_port_t* port = &hba->ports[0];
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (queued) port->sact = 1U << slot;  // write-1-to-set, before the command
    port->ci = 1U << slot;                // write-1-to-set: other slots are untouched
}

// Slots of mask still running (with NCQ a slot stays in SACT until the
// drive reports it done, after it has left CI)
static inline uint32_t running(uint32_t mask) {
    HBA_port_t* port = &hba->ports[0];
    return mask & (port->ci | port->sact);
}

static int port_failed(int write) {
    HBA_port_t* port = &hba->ports[0];
    // Read PxIS with a single 32-bit MMIO load. Folding the mask into a
    // memory-form BT with a REX prefix aborts QEMU 11.0's WHPX emulator.
    if (!ahci_failed) {
        uint32_t status = port->is;
        __asm__ volatile("" : "+r"(status));
        if (!(status & (1U << 30))) return 0;
    }
    if (!ahci_failed) {
        write_serial(write ? "[AHCI] Disk write error!\n" : "[AHCI] Disk read error!\n");
        port->is = 1U << 30;
        ahci_failed = 1;
    }
    return 1;
}

// Interrupts only while someone sleeps on the disk (like NAPI's interrupt
// mitigation): writes nobody waits for, the file system's save and close
// writes above all, end without an interrupt each, which used to land on
// whatever ran next. A sleeper turns the end-of-command interrupts on before
// its last look at the slots (a status bit already set raises one at once)
// and the last sleeper out turns them off again; task file errors always
// interrupt. Until the first interrupt shows that they work, all stay on.
#define PORT_IE_DONE ((1U << 0) | (1U << 3) | (1U << 30))
#define PORT_IE_IDLE (1U << 30)
PX_BSS static int ie_sleepers;
PX_SIDE static void ie_enter(void) {
    if (__atomic_add_fetch(&ie_sleepers, 1, __ATOMIC_SEQ_CST) == 1)
        hba->ports[0].ie = PORT_IE_DONE;
}
PX_SIDE static void ie_exit(void) {
    if (__atomic_sub_fetch(&ie_sleepers, 1, __ATOMIC_SEQ_CST) == 0) {
        hba->ports[0].ie = PORT_IE_IDLE;
        // someone came in meanwhile and may have turned them on before we
        // turned them off: on again
        if (__atomic_load_n(&ie_sleepers, __ATOMIC_SEQ_CST)) hba->ports[0].ie = PORT_IE_DONE;
    }
}

// The first interrupt shows they work: from then on, only sleepers want them
PX_SIDE static void ie_first(void) {
    ahci_irq_ok = 1;
    if (!__atomic_load_n(&ie_sleepers, __ATOMIC_SEQ_CST)) {
        hba->ports[0].ie = PORT_IE_IDLE;
        if (__atomic_load_n(&ie_sleepers, __ATOMIC_SEQ_CST)) hba->ports[0].ie = PORT_IE_DONE;
    }
}

// Sleep until a slot of left ends (or the cap), interrupts on meanwhile
PX_SIDE static void sleep_on(uint32_t left) {
    ie_enter();
    if (running(left)) {
        __atomic_add_fetch(&ahci_sleeps, 1, __ATOMIC_RELAXED);
        sched_wait(DISK_WAIT_CAP_MS);
    }
    ie_exit();
}

// Wait until no slot of mask runs. me: the program may sleep meanwhile
// (only when another program wants this core; alone, polling sees the end
// sooner than a wake from the idle loop). The handler wakes us when any of
// the slots ends; every sleep is capped at DISK_WAIT_CAP_MS.
static int wait_slots(uint32_t mask, process_t* me, int write) {
    for (;;) {
        uint32_t left = running(mask);
        if (!left) return 1;
        if (port_failed(write)) return 0;
        if (me && sched_core_wanted()) {
            __atomic_store_n(&me->wake_flag, 0, __ATOMIC_RELEASE);
            for (uint32_t m = left; m; m &= m - 1)
                __atomic_store_n(&slot_waiter[__builtin_ctz(m)], me, __ATOMIC_SEQ_CST);
            sleep_on(left);
            for (uint32_t m = left; m; m &= m - 1) {
                process_t* w = me;
                __atomic_compare_exchange_n(&slot_waiter[__builtin_ctz(m)], &w, NULL, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
            }
        } else {
            __asm__ volatile("pause");
        }
    }
}

// wait_slots's sleep moved to sleep_on (ahci_irq grew by 32); this keeps what follows in place
PX_PAD(wait_slots_pad, 128)

// Overlap Hop: writes that do not wait. The file system writer (one at a
// time, under the fs lock) sends a file's data runs and both FAT copies
// without waiting for each; they run side by side (NCQ: the drive takes
// them all at once; without it the HBA still starts the next one with no
// gap). Their slots are wb_mask. Anything that must come after them (the
// directory entry that points at the new clusters, an old chain's frees)
// is a plain write, and a plain write first waits for all of them. Every
// command first waits for an unfinished write to the sectors it touches,
// so nothing reads half-written sectors and two writes to one sector never
// race. Async commands (these and batched reads) hold at most async_cap
// slots between them, so plain commands always find a slot.
static uint32_t wb_mask;              // writer's slots in flight
static int wb_ok = 1;
static uint64_t slot_lba[32];
static uint32_t slot_cnt[32];
static int async_cap, async_used;
uint64_t ahci_async, ahci_overlap_waits;   // for `locks`

static void wait_overlap(uint64_t lba, uint32_t count) {
    uint32_t m = __atomic_load_n(&wb_mask, __ATOMIC_ACQUIRE);
    for (; m; m &= m - 1) {
        int s = __builtin_ctz(m);
        if (slot_lba[s] < lba + count && lba < slot_lba[s] + slot_cnt[s]) {
            __atomic_add_fetch(&ahci_overlap_waits, 1, __ATOMIC_RELAXED);
            while ((__atomic_load_n(&wb_mask, __ATOMIC_ACQUIRE) & (1U << s)) && running(1U << s))
                __asm__ volatile("pause");
        }
    }
}

static int take_async(void) {
    int u = __atomic_load_n(&async_used, __ATOMIC_RELAXED);
    while (u < async_cap)
        if (__atomic_compare_exchange_n(&async_used, &u, u + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return 1;
    return 0;
}

static void give_async(int n) {
    if (n) __atomic_sub_fetch(&async_used, n, __ATOMIC_RELEASE);
}

// The writer's async writes are all on the disk: their slots go back.
// 0 if any failed (or failed before, since the last drain).
int ahci_write_drain(void) {
    uint32_t m = wb_mask;
    if (!m) { int ok = wb_ok; wb_ok = 1; return ok; }
    process_t* me = may_sleep_now() && ahci_irq_ok ? current_process : NULL;
    int ok = wait_slots(m, me, 1) && wb_ok;
    __atomic_store_n(&wb_mask, 0, __ATOMIC_RELEASE);
    for (uint32_t k = m; k; k &= k - 1) give_slot(__builtin_ctz(k));
    give_async(__builtin_popcount(m));
    wb_ok = 1;
    return ok;
}

// Nothing sent without waiting is in flight or has failed: a drain would
// have nothing to do (small enough to be inlined where it is asked)
int ahci_write_idle(void) {
    return !__atomic_load_n(&wb_mask, __ATOMIC_ACQUIRE) && wb_ok;
}

// ahci_write_drain is now inlined where it is used; this keeps the code
// after it where it was (kernel/layout.order)
PX_PAD(ahci_write_drain_pad, 240)

// A plain command: waits for its own end
static int ahci_cmd(uint64_t lba, uint32_t count, const uint64_t* prd_phys,
                    const uint32_t* prd_bytes, int nprd, int write, int may_sleep) {
    if (hba == NULL || count == 0 || count > 8192 || nprd < 1 || nprd > AHCI_MAX_PRD) return 0;
    if (write && wb_mask && !ahci_write_drain()) return 0;
    wait_overlap(lba, count);
    int slot = take_slot();
    if (LOCKSTAT_ON) __atomic_add_fetch(&ahci_lock.acquired, 1, __ATOMIC_RELAXED);
    fill_slot(slot, lba, count, prd_phys, prd_bytes, nprd, write, 0);
    process_t* me = NULL;
    if (may_sleep && ahci_irq_ok && smp_percpu_ready) me = current_process;
    issue(slot, ahci_ncq);
    int ok = wait_slots(1U << slot, me, write);
    give_slot(slot);
    return ok;
}

uint64_t ahci_writes;   // sectors written, for `locks`
uint64_t ahci_cmds;     // commands sent, reads and writes

// A program's disk command may sleep while it fills the file cache or saves
// a file (disk_sleep, set inside a system call). Reads into the sector cache
// never do: others spin on a sector being filled.
static int may_sleep_now(void) {
    if (!smp_percpu_ready) return 0;
    process_t* p = current_process;
    return p && p->in_sys && p->disk_sleep;
}

// Send a write and go on. Its memory must stay as it is until
// ahci_write_drain (or a plain write) returns.
int ahci_write_async(uint64_t lba, uint32_t count, const uint64_t* phys,
                     const uint32_t* bytes, int n) {
    if (hba == NULL || count == 0 || count > 8192 || n < 1 || n > AHCI_MAX_PRD) return 0;
    if (!take_async()) {
        // All async slots in use: ours (drain them) or batched reads (wait)
        if (wb_mask) { if (!ahci_write_drain()) return 0; }
        if (!take_async()) return ahci_rw_pieces(lba, count, phys, bytes, n, 1);
    }
    wait_overlap(lba, count);
    int slot = take_slot();
    if (LOCKSTAT_ON) __atomic_add_fetch(&ahci_lock.acquired, 1, __ATOMIC_RELAXED);
    slot_lba[slot] = lba;
    slot_cnt[slot] = count;
    fill_slot(slot, lba, count, phys, bytes, n, 1, 0);
    __atomic_or_fetch(&wb_mask, 1U << slot, __ATOMIC_RELEASE);
    issue(slot, ahci_ncq);
    __atomic_add_fetch(&ahci_cmds, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&ahci_async, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&ahci_writes, count, __ATOMIC_RELAXED);
    return 1;
}

// Order Hop: everything the drive has finished so far is made safe from a
// power cut (FLUSH CACHE). A drive that keeps finished writes in a cache may
// otherwise lose any of them, in any order, when the power goes, so this is
// the barrier between writes that must reach the platter in order. A drive
// with its write cache off needs none (a finished write is already safe).
// A flush is not a queued command, so it may only start once nothing else
// runs: it takes every command slot first (a slot goes back only once its
// command has ended), so the paths that issue commands carry no extra test.
PX_BSS int ahci_wcache;                  // the drive's write cache is on
PX_BSS static uint8_t ahci_flush_cmd;    // FLUSH CACHE EXT, or FLUSH CACHE
PX_BSS uint64_t ahci_flushes, ahci_flush_cycles;

PX_COLD int ahci_flush(void) {
    if (hba == NULL) return 0;
    if (!ahci_wcache) return 1;
    int ok = wb_mask ? ahci_write_drain() : 1;
    uint32_t all = ahci_slots >= 32 ? 0xFFFFFFFFu : (1u << ahci_slots) - 1;
    uint32_t got = 0;
    while (got != all) {
        // Stage 52: a batched read's slot may wait on one more slot before
        // it goes back (a plain read before the batch settles). Taking every
        // free slot then waiting for that one hung two cores for good, so
        // none is held while any batch is out: they all come back first.
        if (__atomic_load_n(&async_used, __ATOMIC_ACQUIRE)) {
            if (got) { __atomic_fetch_and(&slot_busy, ~got, __ATOMIC_RELEASE); got = 0; }
            if (may_sleep_now()) sched_yield(); else __asm__ volatile("pause");
            continue;
        }
        uint32_t busy = __atomic_load_n(&slot_busy, __ATOMIC_RELAXED);
        uint32_t free = ~busy & all;
        if (free && __atomic_compare_exchange_n(&slot_busy, &busy, busy | free, 0,
                                                __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            got |= free;
            continue;
        }
        if (may_sleep_now()) sched_yield(); else __asm__ volatile("pause");
    }
    uint64_t t0 = __builtin_ia32_rdtsc();
    if (ok) {
        fill_slot(0, 0, 0, NULL, NULL, 0, 0, ahci_flush_cmd);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        hba->ports[0].ci = 1U;
        while (running(1U)) {
            if (port_failed(1)) { ok = 0; break; }
            __asm__ volatile("pause");
        }
    }
    ahci_flush_cycles += __builtin_ia32_rdtsc() - t0;
    __atomic_fetch_and(&slot_busy, ~all, __ATOMIC_RELEASE);
    ahci_flushes++;
    __atomic_add_fetch(&ahci_cmds, 1, __ATOMIC_RELAXED);
    return ok;
}

// Batched reads: a caller sends several reads, then waits for them all.
// Each batch holds at most AHCI_BATCH_MAX slots; one that would hold more
// first waits for the ones it has.
#define AHCI_BATCH_MAX 12
void ahci_batch_init(ahci_batch_t* b) { b->mask = 0; b->ok = 1; }

static int batch_settle(ahci_batch_t* b) {
    if (!b->mask) return b->ok;
    process_t* me = may_sleep_now() && ahci_irq_ok ? current_process : NULL;
    if (!wait_slots(b->mask, me, 0)) b->ok = 0;
    for (uint32_t k = b->mask; k; k &= k - 1) give_slot(__builtin_ctz(k));
    give_async(__builtin_popcount(b->mask));
    b->mask = 0;
    return b->ok;
}

int ahci_batch_read(ahci_batch_t* b, uint64_t lba, uint32_t count, const uint64_t* phys,
                    const uint32_t* bytes, int n) {
    if (!b->ok) return 0;
    if (__builtin_popcount(b->mask) >= AHCI_BATCH_MAX && !batch_settle(b)) return 0;
    if (!take_async()) {
        if (!batch_settle(b)) return 0;
        if (!take_async()) {           // others hold them: read it plainly
            b->ok = ahci_rw_pieces(lba, count, phys, bytes, n, 0);
            return b->ok;
        }
    }
    wait_overlap(lba, count);
    int slot = take_slot();
    if (LOCKSTAT_ON) __atomic_add_fetch(&ahci_lock.acquired, 1, __ATOMIC_RELAXED);
    fill_slot(slot, lba, count, phys, bytes, n, 0, 0);
    b->mask |= 1U << slot;
    issue(slot, ahci_ncq);
    __atomic_add_fetch(&ahci_cmds, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&ahci_async, 1, __ATOMIC_RELAXED);
    return 1;
}

int ahci_batch_wait(ahci_batch_t* b) { return batch_settle(b); }

static int ahci_rw(uint64_t lba, uint32_t count, uint16_t* buf, int write) {
    uint64_t phys = (uint64_t)buf - HHDM_OFFSET;
    uint32_t bytes = count * 512;
    int ok = ahci_cmd(lba, count, &phys, &bytes, 1, write, write && may_sleep_now());
    __atomic_add_fetch(&ahci_cmds, 1, __ATOMIC_RELAXED);
    if (ok && write) __atomic_add_fetch(&ahci_writes, count, __ATOMIC_RELAXED);
    return ok;
}

int ahci_read(uint64_t lba, uint32_t count, uint16_t* buf) {
    return ahci_rw(lba, count, buf, 0);
}

// Stage 54: the link-time inliner now puts every ahci_write inline; this
// keeps the 144 bytes its own copy had, so the code after it stays put
PX_PAD(ahci_write_pad, 144)

// Stage 59: always inline (the link-time inliner had started keeping a copy
// for hold_sync once the home map's code was added)
__attribute__((always_inline)) int ahci_write(uint64_t lba, uint32_t count, const uint16_t* buf) {
    return ahci_rw(lba, count, (uint16_t*)buf, 1);
}

int ahci_rw_pieces(uint64_t lba, uint32_t count, const uint64_t* phys,
                   const uint32_t* bytes, int n, int write) {
    int ok = ahci_cmd(lba, count, phys, bytes, n, write, may_sleep_now());
    __atomic_add_fetch(&ahci_cmds, 1, __ATOMIC_RELAXED);
    if (ok && write) __atomic_add_fetch(&ahci_writes, count, __ATOMIC_RELAXED);
    return ok;
}

// Is the drive's write cache on (word 85 bit 5), and which flush does it
// take (word 83 bit 13: FLUSH CACHE EXT)? A drive that did not answer
// IDENTIFY is taken to have its cache on with the plain FLUSH CACHE.
PX_COLD static void ahci_identify_cache(int ok, const uint16_t* id) {
    ahci_wcache = ok ? (id[85] & (1U << 5)) != 0 : 1;
    ahci_flush_cmd = ok && (id[83] & (1U << 13)) ? 0xEA : 0xE7;
    write_serial(ahci_wcache ? PX_STR("[AHCI] Write cache on: ordered saves flush it\n")
                             : PX_STR("[AHCI] Write cache off\n"));
}

// IDENTIFY DEVICE at start-up: does the drive queue commands (NCQ), and how
// deep. Polled, before interrupts are on.
static void ahci_identify(void) {
    void* ph = pmm_alloc_page();
    if (!ph) return;
    uint16_t* id = (uint16_t*)((uint64_t)ph + HHDM_OFFSET);
    for (int i = 0; i < 256; i++) id[i] = 0;
    uint64_t p = (uint64_t)ph;
    uint32_t b = 512;
    int slot = take_slot();
    fill_slot(slot, 0, 1, &p, &b, 1, 0, 0xEC);
    issue(slot, 0);
    int ok = 1;
    for (uint64_t spin = 0; running(1U << slot); spin++) {
        if (port_failed(0) || spin > 200000000ull) { ok = 0; break; }
        __asm__ volatile("pause");
    }
    give_slot(slot);
    if (!ok) {                            // no answer: plain commands only
        hba->ports[0].is = 1U << 30;
        ahci_failed = 0;
    }
    if (ok && (hba->cap & (1U << 30)) && (id[76] & (1U << 8))) {
        int depth = (id[75] & 31) + 1;
        if (depth < ahci_slots) ahci_slots = depth;
        ahci_ncq = 1;
    }
    async_cap = ahci_slots >= 16 ? ahci_slots - 8 : ahci_slots / 2;
    ahci_identify_cache(ok, id);
    write_serial(ahci_ncq ? "[AHCI] NCQ on, depth " : "[AHCI] No NCQ, slots ");
    write_serial_hex((uint64_t)ahci_slots);
    write_serial("\n");
    pmm_free_page(ph);
}


// --- GPT & FAT32 File System ---
