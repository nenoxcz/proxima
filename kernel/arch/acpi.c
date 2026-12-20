// Minimal ACPI table walk: RSDP -> XSDT/RSDT -> MADT ("APIC").
// Only what SMP bring-up needs: the CPU list and the APIC addresses.
#include "px_cold.h"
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

// --- Power off (ACPI S5) ---
// The FADT says where the PM1a control port is; the DSDT's \_S5 package
// says what to write there. Found once at boot, used by `off`.
static uint16_t pm1a_cnt, pm1b_cnt;
static uint16_t slp_typa, slp_typb;
static int s5_ok;

static void find_s5(const struct rsdp* rsdp) {
    uint8_t* fadt = (uint8_t*)find_table(rsdp, "FACP");
    if (!fadt) return;
    uint32_t flen = ((struct sdt_header*)fadt)->length;
    pm1a_cnt = (uint16_t)*(uint32_t*)(fadt + 64);
    pm1b_cnt = (uint16_t)*(uint32_t*)(fadt + 68);
    uint64_t dsdt_phys = *(uint32_t*)(fadt + 40);
    if (flen >= 148 && *(uint64_t*)(fadt + 140)) dsdt_phys = *(uint64_t*)(fadt + 140);
    if (!dsdt_phys) return;
    uint8_t* d = (uint8_t*)phys_to_virt(dsdt_phys);
    uint32_t len = ((struct sdt_header*)d)->length;
    for (uint32_t i = sizeof(struct sdt_header); i + 12 < len; i++) {
        if (d[i] != '_' || d[i + 1] != 'S' || d[i + 2] != '5' || d[i + 3] != '_') continue;
        // NameOp "_S5_" PackageOp PkgLength NumElements value value ...
        uint32_t k = i + 4;
        if (d[k] != 0x12) continue;
        k++;
        k += (uint32_t)((d[k] >> 6) & 3) + 1;     // skip the package length
        k++;                                      // element count
        uint16_t v[2];
        for (int e = 0; e < 2; e++) {
            if (d[k] == 0x0A) { v[e] = d[k + 1]; k += 2; }   // BytePrefix
            else if (d[k] == 0x00 || d[k] == 0x01) { v[e] = d[k]; k++; }  // Zero / One
            else { v[e] = d[k]; k++; }
        }
        slp_typa = (uint16_t)(v[0] << 10);
        slp_typb = (uint16_t)(v[1] << 10);
        s5_ok = pm1a_cnt != 0;
        return;
    }
}

void acpi_poweroff(void) {
    __asm__ volatile("cli");
    if (s5_ok) {
        __asm__ volatile("outw %0, %1" : : "a"((uint16_t)(slp_typa | 0x2000)), "Nd"(pm1a_cnt));
        if (pm1b_cnt)
            __asm__ volatile("outw %0, %1" : : "a"((uint16_t)(slp_typb | 0x2000)), "Nd"(pm1b_cnt));
    }
    // QEMU's fixed ports, in case the tables said nothing useful
    __asm__ volatile("outw %0, %1" : : "a"((uint16_t)0x2000), "Nd"((uint16_t)0x604));
    __asm__ volatile("outw %0, %1" : : "a"((uint16_t)0x2000), "Nd"((uint16_t)0xB004));
}

void acpi_reboot(void) {
    __asm__ volatile("cli");
    __asm__ volatile("outb %0, %1" : : "a"((uint8_t)0x06), "Nd"((uint16_t)0xCF9));   // reset control
    for (int i = 0; i < 100000; i++) __asm__ volatile("pause");
    __asm__ volatile("outb %0, %1" : : "a"((uint8_t)0xFE), "Nd"((uint16_t)0x64));    // keyboard controller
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

    find_s5(rsdp);
    write_serial(s5_ok ? "[ACPI] Power off: S5 found\n" : "[ACPI] Power off: no S5\n");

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

// Stage 45: is there a table with this signature (the TPM driver asks for
// "TPM2" before it touches the TPM's registers)
PX_COLD int acpi_has_table(uint64_t rsdp_phys, const char* sig) {
    if (rsdp_phys == 0 || rsdp_phys >= 0x100000000ULL) return 0;
    struct rsdp* rsdp = (struct rsdp*)phys_to_virt(rsdp_phys);
    if (!sig_eq(rsdp->signature, PX_STR("RSD PTR "), 8) || !checksum_ok(rsdp, 20)) return 0;
    return find_table(rsdp, sig) != NULL;
}
