// Minimal ACPI table walk: RSDP -> XSDT/RSDT -> MADT ("APIC").
// Only what SMP bring-up needs: the CPU list and the APIC addresses.
#include <stdint.h>
#include <stddef.h>
#include "acpi.h"
#include "mm.h"
#include "serial.h"
#include "kstring.h"

struct acpi_madt_info acpi_madt;

struct rsdp {
    char signature[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_address;
    uint32_t length;          // ACPI 2.0+
    uint64_t xsdt_address;    // ACPI 2.0+
    uint8_t extended_checksum;
    uint8_t reserved[3];
} __attribute__((packed));

struct sdt_header {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed));

struct madt {
    struct sdt_header header;
    uint32_t lapic_address;
    uint32_t flags;
    uint8_t entries[];
} __attribute__((packed));

static void* phys_to_virt(uint64_t phys) {
    return (void*)(phys + HHDM_OFFSET);
}

static int checksum_ok(const void* data, uint32_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; i++) sum += p[i];
    return sum == 0;
}

static int sig_eq(const char* a, const char* b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static struct sdt_header* find_table(const struct rsdp* rsdp, const char* sig) {
    int use_xsdt = rsdp->revision >= 2 && rsdp->xsdt_address != 0;
    uint64_t root_phys = use_xsdt ? rsdp->xsdt_address : rsdp->rsdt_address;
    if (root_phys == 0 || root_phys >= 0x100000000ULL) return NULL;

    struct sdt_header* root = (struct sdt_header*)phys_to_virt(root_phys);
    if (!checksum_ok(root, root->length)) {
        write_serial("[ACPI] Root table checksum bad\n");
        return NULL;
    }
    uint32_t entry_size = use_xsdt ? 8 : 4;
    uint32_t count = (root->length - sizeof(struct sdt_header)) / entry_size;
    uint8_t* entries = (uint8_t*)root + sizeof(struct sdt_header);

    for (uint32_t i = 0; i < count; i++) {
        uint64_t phys = 0;
        if (use_xsdt) {
            for (int b = 0; b < 8; b++) phys |= (uint64_t)entries[i * 8 + b] << (b * 8);
        } else {
            for (int b = 0; b < 4; b++) phys |= (uint64_t)entries[i * 4 + b] << (b * 8);
        }
        if (phys == 0 || phys >= 0x100000000ULL) continue;
        struct sdt_header* h = (struct sdt_header*)phys_to_virt(phys);
        if (sig_eq(h->signature, sig, 4) && checksum_ok(h, h->length)) return h;
    }
    return NULL;
}

int acpi_init(uint64_t rsdp_phys) {
    memset(&acpi_madt, 0, sizeof(acpi_madt));
    if (rsdp_phys == 0 || rsdp_phys >= 0x100000000ULL) {
        write_serial("[ACPI] No RSDP from the bootloader\n");
        return 0;
    }
    struct rsdp* rsdp = (struct rsdp*)phys_to_virt(rsdp_phys);
    if (!sig_eq(rsdp->signature, "RSD PTR ", 8) || !checksum_ok(rsdp, 20)) {
        write_serial("[ACPI] RSDP signature or checksum bad\n");
        return 0;
    }

    struct madt* madt = (struct madt*)find_table(rsdp, "APIC");
    if (!madt) {
        write_serial("[ACPI] MADT not found\n");
        return 0;
    }

    acpi_madt.lapic_phys = madt->lapic_address;
    uint8_t* p = madt->entries;
    uint8_t* end = (uint8_t*)madt + madt->header.length;
    while (p + 2 <= end) {
        uint8_t type = p[0], len = p[1];
        if (len < 2 || p + len > end) break;
        if (type == 0 && len >= 8) {
            // Processor local APIC: [2]=ACPI id, [3]=APIC id, [4..7]=flags
            uint32_t flags = p[4] | (p[5] << 8) | (p[6] << 16) | ((uint32_t)p[7] << 24);
            if ((flags & 1) && acpi_madt.cpu_count < ACPI_MAX_CPUS) {
                acpi_madt.lapic_ids[acpi_madt.cpu_count++] = p[3];
            }
        } else if (type == 1 && len >= 12 && acpi_madt.ioapic_phys == 0) {
            // I/O APIC: [4..7]=address, [8..11]=GSI base
            acpi_madt.ioapic_phys = p[4] | (p[5] << 8) | (p[6] << 16) | ((uint32_t)p[7] << 24);
            acpi_madt.ioapic_gsi_base = p[8] | (p[9] << 8) | (p[10] << 16) | ((uint32_t)p[11] << 24);
        }
        p += len;
    }

    write_serial("[ACPI] MADT: CPUs="); write_serial_hex(acpi_madt.cpu_count);
    write_serial(" LAPIC="); write_serial_hex(acpi_madt.lapic_phys);
    write_serial(" IOAPIC="); write_serial_hex(acpi_madt.ioapic_phys);
    write_serial("\n");
    return acpi_madt.cpu_count > 0;
}
