#ifndef PROXIMA_AHCI_H
#define PROXIMA_AHCI_H
#include <stdint.h>

// AHCI SATA driver (drivers/ahci.c). ahci_init() runs the PCI scan itself.
void ahci_init(void);
int ahci_read(uint64_t lba, uint32_t count, uint16_t* buf);
// Write count sectors from buf (physically contiguous HHDM memory)
int ahci_write(uint64_t lba, uint32_t count, const uint16_t* buf);
// Scatter-gather: count sectors to or from n physical pieces (bytes[i]
// even, the pieces add up to count * 512), one command for all of them
// 56 pieces fill a 1 KB command table (128 bytes of header + 16 a piece):
// a command can carry 224 KB of scattered pages, or up to 4 MB of runs
#define AHCI_MAX_PRD 56
#define AHCI_CT_BYTES 1024
int ahci_rw_pieces(uint64_t lba, uint32_t count, const uint64_t* phys,
                   const uint32_t* bytes, int n, int write);
extern uint64_t ahci_writes, ahci_cmds;
// Completion interrupts (after the PIC is set up). A read through
// ahci_rw_pieces sleeps instead of spinning when the calling program has
// disk_sleep set (see Disk Hop in ahci.c).
void ahci_irq_enable(void);
extern int ahci_irq_line;
extern uint64_t ahci_irqs, ahci_sleeps;

#endif
