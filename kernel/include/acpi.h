#ifndef PROXIMA_ACPI_H
#define PROXIMA_ACPI_H
#include <stdint.h>

#define ACPI_MAX_CPUS 64

// What the MADT told us about the machine (arch/acpi.c)
struct acpi_madt_info {
    uint32_t lapic_phys;               // local APIC MMIO base
    int cpu_count;                     // enabled processors
    uint8_t lapic_ids[ACPI_MAX_CPUS];  // their local APIC ids
    uint32_t ioapic_phys;              // first I/O APIC, 0 if none
    uint32_t ioapic_gsi_base;
};

extern struct acpi_madt_info acpi_madt;

// rsdp_phys: physical address of the RSDP. Returns 1 when the MADT was found.
int acpi_init(uint64_t rsdp_phys);

#endif
