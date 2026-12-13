#ifndef PROXIMA_AHCI_H
#define PROXIMA_AHCI_H
#include <stdint.h>

// AHCI SATA driver (drivers/ahci.c). ahci_init() runs the PCI scan itself.
void ahci_init(void);
int ahci_read(uint64_t lba, uint32_t count, uint16_t* buf);
// Write count sectors from buf (physically contiguous HHDM memory)
int ahci_write(uint64_t lba, uint32_t count, const uint16_t* buf);
extern uint64_t ahci_writes;

#endif
