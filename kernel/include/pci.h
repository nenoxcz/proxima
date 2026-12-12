#ifndef PROXIMA_PCI_H
#define PROXIMA_PCI_H
#include <stdint.h>

struct pci_device {
    uint8_t bus;
    uint8_t slot;
    uint8_t func;
    uint16_t vendor;
    uint16_t device;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t prog_if;
    uint32_t bar5;
};

extern struct pci_device ahci_dev;
extern int ahci_found;

uint32_t pci_read_config(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void pci_scan(void);

#endif
