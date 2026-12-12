#include <stdint.h>
#include "io.h"
#include "serial.h"
#include "pci.h"

// --- PCI Scan & AHCI SATA Disk Driver ---
uint32_t pci_read_config(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t address = ((uint32_t)bus << 16) |
                       ((uint32_t)slot << 11) |
                       ((uint32_t)func << 8) |
                       (offset & 0xFC) |
                       0x80000000;
    outl(0xCF8, address);
    return inl(0xCFC);
}

struct pci_device ahci_dev;
int ahci_found = 0;

void pci_scan() {
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            for (int func = 0; func < 8; func++) {
                uint32_t reg0 = pci_read_config(bus, slot, func, 0x00);
                uint16_t vendor = reg0 & 0xFFFF;
                if (vendor == 0xFFFF) {
                    if (func == 0) break;
                    continue;
                }
                
                uint32_t reg8 = pci_read_config(bus, slot, func, 0x08);
                uint8_t class_code = (reg8 >> 24) & 0xFF;
                uint8_t subclass = (reg8 >> 16) & 0xFF;
                uint8_t prog_if = (reg8 >> 8) & 0xFF;
                
                if (class_code == 0x01 && subclass == 0x06 && prog_if == 0x01) {
                    ahci_dev.bus = bus;
                    ahci_dev.slot = slot;
                    ahci_dev.func = func;
                    ahci_dev.vendor = vendor;
                    ahci_dev.device = (reg0 >> 16) & 0xFFFF;
                    ahci_dev.class_code = class_code;
                    ahci_dev.subclass = subclass;
                    ahci_dev.prog_if = prog_if;
                    ahci_dev.bar5 = pci_read_config(bus, slot, func, 0x24);
                    ahci_found = 1;
                    
                    write_serial("[PCI] Found SATA AHCI Controller!\n");
                    write_serial(" - Vendor: "); write_serial_hex(vendor);
                    write_serial(", Device: "); write_serial_hex(ahci_dev.device);
                    write_serial(", BAR5: "); write_serial_hex(ahci_dev.bar5);
                    write_serial("\n");
                    return;
                }
            }
        }
    }
    write_serial("[PCI] SATA AHCI Controller NOT found!\n");
}

