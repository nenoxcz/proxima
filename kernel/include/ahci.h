#ifndef PROXIMA_AHCI_H
#define PROXIMA_AHCI_H
#include <stdint.h>

// AHCI SATA driver (drivers/ahci.c). ahci_init() runs the PCI scan itself.
void ahci_init(void);
int ahci_read(uint64_t lba, uint32_t count, uint16_t* buf);

#endif
