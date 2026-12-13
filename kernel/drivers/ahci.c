#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "pci.h"
#include "ahci.h"
#include "spinlock.h"
#include "smp.h"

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
    
    // One command table per slot (256 bytes each, 16 to a page), so every
    // core can have its own slot and issue commands without a shared lock
    HBA_cmd_header_t* cmd_hdr = (HBA_cmd_header_t*)cl_page;
    ahci_slots = (int)((hba->cap >> 8) & 0x1F) + 1;
    for (int i = 0; i < ahci_slots; i++) {
        if (i % 16 == 0) {
            ct_phys = (uint64_t)pmm_alloc_page();
            uint8_t* ct_bytes = (uint8_t*)(ct_phys + HHDM_OFFSET);
            for (int k = 0; k < 4096; k++) ct_bytes[k] = 0;
        }
        uint64_t t = ct_phys + (uint64_t)(i % 16) * 256;
        cmd_hdr[i].ctba = (uint32_t)t;
        cmd_hdr[i].ctbau = (uint32_t)(t >> 32);
        cmd_hdr[i].prdtl = 1;
    }
    write_serial("[AHCI] Command slots: "); write_serial_hex((uint64_t)ahci_slots); write_serial("\n");
    
    start_port(port);
    write_serial("[AHCI] Port 0 initialized.\n");
}

// Each core issues on its own command slot (core index modulo the slot
// count). The HBA runs queued slots one after another, so cores never wait
// on each other in software; the per-slot lock only matters when there are
// more cores than slots. ahci_lock is kept for `locks`: it counts commands.
spinlock_t ahci_lock = SPINLOCK_INIT;
static spinlock_t slot_lock[32];

// One command on this core's slot: READ DMA EXT or WRITE DMA EXT of count
// sectors, gathered from (or scattered to) nprd physical pieces, each an
// even number of bytes. Every slot's command table has room for
// AHCI_MAX_PRD pieces (256 bytes: 128 of header, 16 per piece).
static int ahci_cmd(uint64_t lba, uint32_t count, const uint64_t* prd_phys,
                    const uint32_t* prd_bytes, int nprd, int write) {
    if (hba == NULL || count == 0 || count > 8192 || nprd < 1 || nprd > AHCI_MAX_PRD) return 0;
    int slot = smp_percpu_ready ? this_cpu()->index % ahci_slots : 0;
    uint64_t fl = spin_lock_irqsave(&slot_lock[slot]);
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

    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    port->ci = 1U << slot;        // write-1-to-set: other slots are untouched

    int ok = 1;
    while (port->ci & (1U << slot)) {
        if (port->is & (1U << 30)) {   // task file error
            write_serial(write ? "[AHCI] Disk write error!\n" : "[AHCI] Disk read error!\n");
            port->is = 1U << 30;
            ok = 0;
            break;
        }
        __asm__ volatile("pause");
    }
    spin_unlock_irqrestore(&slot_lock[slot], fl);
    return ok;
}

uint64_t ahci_writes;   // sectors written, for `locks`
uint64_t ahci_cmds;     // commands sent, reads and writes

static int ahci_rw(uint64_t lba, uint32_t count, uint16_t* buf, int write) {
    uint64_t phys = (uint64_t)buf - HHDM_OFFSET;
    uint32_t bytes = count * 512;
    int ok = ahci_cmd(lba, count, &phys, &bytes, 1, write);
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
    int ok = ahci_cmd(lba, count, phys, bytes, n, write);
    __atomic_add_fetch(&ahci_cmds, 1, __ATOMIC_RELAXED);
    if (ok && write) __atomic_add_fetch(&ahci_writes, count, __ATOMIC_RELAXED);
    return ok;
}


// --- GPT & FAT32 File System ---
