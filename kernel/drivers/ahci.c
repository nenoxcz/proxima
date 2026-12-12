#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "pci.h"
#include "ahci.h"
#include "spinlock.h"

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
    
    HBA_cmd_header_t* cmd_hdr = (HBA_cmd_header_t*)cl_page;
    void* ct_phys = pmm_alloc_page();
    void* ct_page = (void*)((uint64_t)ct_phys + HHDM_OFFSET);
    
    uint8_t* ct_bytes = (uint8_t*)ct_page;
    for (int i = 0; i < 4096; i++) ct_bytes[i] = 0;
    
    cmd_hdr[0].ctba = (uint32_t)(uint64_t)ct_phys;
    cmd_hdr[0].ctbau = (uint32_t)((uint64_t)ct_phys >> 32);
    cmd_hdr[0].prdtl = 1;
    
    start_port(port);
    write_serial("[AHCI] Port 0 initialized.\n");
}

// One command slot, shared by every core
static spinlock_t ahci_lock = SPINLOCK_INIT;
static int ahci_read_locked(uint64_t lba, uint32_t count, uint16_t* buf);

int ahci_read(uint64_t lba, uint32_t count, uint16_t* buf) {
    if (hba == NULL) return 0;
    uint64_t fl = spin_lock_irqsave(&ahci_lock);
    int ok = ahci_read_locked(lba, count, buf);
    spin_unlock_irqrestore(&ahci_lock, fl);
    return ok;
}

static int ahci_read_locked(uint64_t lba, uint32_t count, uint16_t* buf) {
    HBA_port_t* port = &hba->ports[0];
    
    port->is = (uint32_t)-1;
    int spin = 0;
    int slot = 0;
    
    uint64_t cl_phys = ((uint64_t)port->clbu << 32) | port->clb;
    HBA_cmd_header_t* cl = (HBA_cmd_header_t*)(cl_phys + HHDM_OFFSET);
    HBA_cmd_header_t* cmd_hdr = &cl[slot];
    
    cmd_hdr->cfl = sizeof(FIS_REG_H2D_t) / sizeof(uint32_t);
    cmd_hdr->w = 0;
    cmd_hdr->prdtl = 1;
    
    uint64_t ctba = ((uint64_t)cmd_hdr->ctbau << 32) | cmd_hdr->ctba;
    HBA_cmd_table_t* cmd_tbl = (HBA_cmd_table_t*)(ctba + HHDM_OFFSET);
    uint64_t buf_phys = (uint64_t)buf - HHDM_OFFSET;
    cmd_tbl->prdt_entry[0].dba = (uint32_t)buf_phys;
    cmd_tbl->prdt_entry[0].dbau = (uint32_t)(buf_phys >> 32);
    cmd_tbl->prdt_entry[0].dbc = (count * 512) - 1;
    cmd_tbl->prdt_entry[0].i = 1;
    
    FIS_REG_H2D_t* fis = (FIS_REG_H2D_t*)(cmd_tbl->cfis);
    uint8_t* fis_bytes = (uint8_t*)fis;
    for (size_t i = 0; i < sizeof(FIS_REG_H2D_t); i++) fis_bytes[i] = 0;
    
    fis->fis_type = 0x27;
    fis->c = 1;
    fis->command = 0x25;
    
    fis->lba0 = (uint8_t)lba;
    fis->lba1 = (uint8_t)(lba >> 8);
    fis->lba2 = (uint8_t)(lba >> 16);
    fis->device = 0x40;
    
    fis->lba3 = (uint8_t)(lba >> 24);
    fis->lba4 = (uint8_t)(lba >> 32);
    fis->lba5 = (uint8_t)(lba >> 40);
    
    fis->countl = (uint8_t)count;
    fis->counth = (uint8_t)(count >> 8);
    
    while ((port->tfd & (0x80 | 0x08)) && spin < 1000000) {
        spin++;
    }
    if (spin == 1000000) {
        write_serial("[AHCI] Port hung!\n");
        return 0;
    }
    
    port->ci = (1 << slot);
    
    while (1) {
        if ((port->ci & (1 << slot)) == 0) break;
        if (port->is & (1 << 30)) {
            write_serial("[AHCI] Disk read error!\n");
            return 0;
        }
    }
    
    if (port->is & (1 << 30)) {
        write_serial("[AHCI] Disk read error (post)!\n");
        return 0;
    }
    return 1;
}

// --- GPT & FAT32 File System ---
