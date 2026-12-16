#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "pci.h"
#include "ahci.h"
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

static int ahci_irq(void) {
    if (!hba || !(hba->is & 1)) return 0;     // not port 0 (the line may be shared)
    HBA_port_t* port = &hba->ports[0];
    uint32_t is = port->is;
    port->is = is;                            // write 1 to clear
    hba->is = 1;
    __atomic_add_fetch(&ahci_irqs, 1, __ATOMIC_RELAXED);
    if (is & (1U << 30)) ahci_failed = 1;
    ahci_irq_ok = 1;
    uint32_t ci = port->ci;
    int woke = 0;
    for (int s = 0; s < ahci_slots; s++) {
        process_t* w = slot_waiter[s];
        if (!w || ((ci & (1U << s)) && !ahci_failed)) continue;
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
    port->ie = (1U << 0) | (1U << 30);        // D2H register FIS, task file error
    hba->ghc |= 2;                            // interrupts on
    write_serial("[AHCI] Completion interrupts on line ");
    write_serial_hex(line);
    write_serial("\n");
}

// One command: READ DMA EXT or WRITE DMA EXT of count sectors, gathered
// from (or scattered to) nprd physical pieces, each an even number of
// bytes. Every slot's command table has room for AHCI_MAX_PRD pieces
// (AHCI_CT_BYTES: 128 of header, 16 per piece). may_sleep: nothing that cannot sleep
// spins waiting on this command (see Disk Hop above, fat32.c Writer Hop).
static int ahci_cmd(uint64_t lba, uint32_t count, const uint64_t* prd_phys,
                    const uint32_t* prd_bytes, int nprd, int write, int may_sleep) {
    if (hba == NULL || count == 0 || count > 8192 || nprd < 1 || nprd > AHCI_MAX_PRD) return 0;
    int slot = take_slot();
    __atomic_add_fetch(&ahci_lock.acquired, 1, __ATOMIC_RELAXED);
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
    fis->command = write ? 0x35 : 0x25;   // WRITE / READ DMA EXT
    fis->lba0 = (uint8_t)lba;
    fis->lba1 = (uint8_t)(lba >> 8);
    fis->lba2 = (uint8_t)(lba >> 16);
    fis->device = 0x40;
    fis->lba3 = (uint8_t)(lba >> 24);
    fis->lba4 = (uint8_t)(lba >> 32);
    fis->lba5 = (uint8_t)(lba >> 40);
    fis->countl = (uint8_t)count;
    fis->counth = (uint8_t)(count >> 8);

    process_t* me = NULL;
    if (may_sleep && ahci_irq_ok && smp_percpu_ready) {
        me = current_process;
        if (me) {
            __atomic_store_n(&me->wake_flag, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&slot_waiter[slot], me, __ATOMIC_SEQ_CST);
        }
    }

    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    port->ci = 1U << slot;        // write-1-to-set: other slots are untouched

    int ok = 1;
    while (port->ci & (1U << slot)) {
        if (ahci_failed || (port->is & (1U << 30))) {   // task file error
            write_serial(write ? "[AHCI] Disk write error!\n" : "[AHCI] Disk read error!\n");
            port->is = 1U << 30;
            ahci_failed = 1;
            ok = 0;
            break;
        }
        // Sleep only when another program wants this core; alone, polling
        // sees the end sooner than a wake from the idle loop
        if (me && sched_core_wanted()) {
            __atomic_add_fetch(&ahci_sleeps, 1, __ATOMIC_RELAXED);
            sched_wait(DISK_WAIT_CAP_MS);
            __atomic_store_n(&me->wake_flag, 0, __ATOMIC_RELEASE);
            // A wake that came early (or none): wait again only while the
            // handler can still find us
            if (!__atomic_load_n(&slot_waiter[slot], __ATOMIC_ACQUIRE) &&
                (port->ci & (1U << slot)))
                __atomic_store_n(&slot_waiter[slot], me, __ATOMIC_SEQ_CST);
        } else {
            __asm__ volatile("pause");
        }
    }
    if (me) __atomic_store_n(&slot_waiter[slot], NULL, __ATOMIC_RELEASE);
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

int ahci_write(uint64_t lba, uint32_t count, const uint16_t* buf) {
    return ahci_rw(lba, count, (uint16_t*)buf, 1);
}

int ahci_rw_pieces(uint64_t lba, uint32_t count, const uint64_t* phys,
                   const uint32_t* bytes, int n, int write) {
    int ok = ahci_cmd(lba, count, phys, bytes, n, write, may_sleep_now());
    __atomic_add_fetch(&ahci_cmds, 1, __ATOMIC_RELAXED);
    if (ok && write) __atomic_add_fetch(&ahci_writes, count, __ATOMIC_RELAXED);
    return ok;
}


// --- GPT & FAT32 File System ---
