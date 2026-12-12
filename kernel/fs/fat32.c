#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "console.h"
#include "kstring.h"
#include "mm.h"
#include "ahci.h"
#include "fat32.h"


typedef struct {
    uint8_t  signature[8];
    uint32_t revision;
    uint32_t header_size;
    uint32_t header_crc32;
    uint32_t reserved;
    uint64_t my_lba;
    uint64_t alternate_lba;
    uint64_t first_usable_lba;
    uint64_t last_usable_lba;
    uint8_t  disk_guid[16];
    uint64_t partition_entry_lba;
    uint32_t num_partition_entries;
    uint32_t partition_entry_size;
    uint32_t partition_entries_crc32;
} __attribute__((packed)) gpt_header_t;

typedef struct {
    uint8_t  type_guid[16];
    uint8_t  unique_guid[16];
    uint64_t starting_lba;
    uint64_t ending_lba;
    uint64_t attributes;
    uint16_t name[36];
} __attribute__((packed)) gpt_entry_t;

typedef struct {
    uint8_t  jmp[3];
    uint8_t  oem[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  num_fats;
    uint16_t root_entry_count;
    uint16_t total_sectors_16;
    uint8_t  media;
    uint16_t fat_size_16;
    uint16_t sectors_per_track;
    uint16_t num_heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors_32;
    uint32_t fat_size_32;
    uint16_t ext_flags;
    uint16_t fs_version;
    uint32_t root_cluster;
    uint16_t fs_info;
    uint16_t backup_boot_sector;
    uint8_t  reserved2[12];
    uint8_t  drive_number;
    uint8_t  reserved3;
    uint8_t  boot_sig;
    uint32_t volume_serial;
    uint8_t  volume_label[11];
    uint8_t  fs_type[8];
} __attribute__((packed)) fat32_bpb_t;


static uint64_t fat32_part_lba = 0;
static uint32_t fat32_spc = 0;          // sectors per cluster
static uint32_t fat32_cluster_bytes = 0; // bytes per cluster
static uint32_t fat32_fat_lba = 0;       // LBA of FAT1
static uint32_t fat32_data_lba = 0;      // LBA of cluster 2
static uint32_t fat32_root_cluster = 0;
static int fat32_ready = 0;

static uint64_t cluster_to_lba(uint32_t cluster) {
    return fat32_data_lba + (uint64_t)(cluster - 2) * fat32_spc;
}

static uint32_t fat32_next_cluster(uint32_t cluster) {
    uint32_t fat_offset = cluster * 4;
    uint32_t fat_sector = fat32_fat_lba + (fat_offset / 512);
    uint32_t entry_index = (fat_offset % 512) / 4;

    void* p = pmm_alloc_page();
    uint32_t* buf = (uint32_t*)((uint64_t)p + HHDM_OFFSET);
    ahci_read(fat_sector, 1, (uint16_t*)buf);
    uint32_t val = buf[entry_index] & 0x0FFFFFFF;
    pmm_free_page(p);
    return val;
}

static int fat32_read_cluster(uint32_t cluster, void* buf) {
    return ahci_read(cluster_to_lba(cluster), fat32_spc, (uint16_t*)buf);
}

int fat32_init() {
    // --- 1. GPT Header (LBA 1) ---
    void* p1 = pmm_alloc_page();
    uint8_t* gbuf = (uint8_t*)((uint64_t)p1 + HHDM_OFFSET);

    if (!ahci_read(1, 1, (uint16_t*)gbuf)) {
        write_serial("[FS] GPT read failed\n");
        pmm_free_page(p1);
        return 0;
    }

    gpt_header_t* gpt = (gpt_header_t*)gbuf;
    if (gpt->signature[0] != 'E' || gpt->signature[1] != 'F' ||
        gpt->signature[2] != 'I' || gpt->signature[3] != ' ' ||
        gpt->signature[4] != 'P' || gpt->signature[5] != 'A' ||
        gpt->signature[6] != 'R' || gpt->signature[7] != 'T') {
        write_serial("[FS] Bad GPT signature\n");
        pmm_free_page(p1);
        return 0;
    }

    uint64_t pe_lba = gpt->partition_entry_lba;
    write_serial("[FS] GPT valid. PE LBA=");
    write_serial_hex(pe_lba);
    write_serial("\n");
    pmm_free_page(p1);

    // --- 2. Partition Entries ---
    void* p2 = pmm_alloc_page();
    uint8_t* pebuf = (uint8_t*)((uint64_t)p2 + HHDM_OFFSET);

    if (!ahci_read(pe_lba, 1, (uint16_t*)pebuf)) {
        write_serial("[FS] PE read failed\n");
        pmm_free_page(p2);
        return 0;
    }

    const uint8_t esp_guid[16] = {
        0x28,0x73,0x2a,0xc1, 0x1f,0xf8, 0xd2,0x11,
        0xba,0x4b, 0x00,0xa0,0xc9,0x3e,0xc9,0x3b
    };

    int found = 0;
    for (int i = 0; i < 4; i++) {
        gpt_entry_t* e = (gpt_entry_t*)(pebuf + i * 128);
        int match = 1;
        for (int j = 0; j < 16; j++) {
            if (e->type_guid[j] != esp_guid[j]) { match = 0; break; }
        }
        if (match) {
            fat32_part_lba = e->starting_lba;
            write_serial("[FS] ESP found LBA ");
            write_serial_hex(fat32_part_lba);
            write_serial(" - ");
            write_serial_hex(e->ending_lba);
            write_serial("\n");
            found = 1;
            break;
        }
    }
    pmm_free_page(p2);
    if (!found) { write_serial("[FS] ESP not found\n"); return 0; }

    // --- 3. FAT32 BPB ---
    void* p3 = pmm_alloc_page();
    uint8_t* bbuf = (uint8_t*)((uint64_t)p3 + HHDM_OFFSET);

    if (!ahci_read(fat32_part_lba, 1, (uint16_t*)bbuf)) {
        write_serial("[FS] BPB read failed\n");
        pmm_free_page(p3);
        return 0;
    }

    fat32_bpb_t* bpb = (fat32_bpb_t*)bbuf;
    fat32_spc = bpb->sectors_per_cluster;
    fat32_cluster_bytes = fat32_spc * bpb->bytes_per_sector;
    fat32_root_cluster = bpb->root_cluster;
    fat32_fat_lba = fat32_part_lba + bpb->reserved_sectors;
    fat32_data_lba = fat32_part_lba + bpb->reserved_sectors +
                     (uint32_t)bpb->num_fats * bpb->fat_size_32;

    write_serial("[FS] BPB: spc=");   write_serial_hex(fat32_spc);
    write_serial(" clusB=");          write_serial_hex(fat32_cluster_bytes);
    write_serial(" root=");           write_serial_hex(fat32_root_cluster);
    write_serial(" fatLBA=");         write_serial_hex(fat32_fat_lba);
    write_serial(" dataLBA=");        write_serial_hex(fat32_data_lba);
    write_serial("\n");

    pmm_free_page(p3);
    fat32_ready = 1;
    return 1;
}

static int fat32_name_cmp(fat32_dirent_t* d, const char* name, const char* ext) {
    int ne = 0;
    for (int i = 0; i < 8; i++) {
        char a = d->name[i];
        char b;
        if (!ne && name[i] != '\0') { b = name[i]; } else { ne = 1; b = ' '; }
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (a != b) return 0;
    }
    int ee = 0;
    for (int i = 0; i < 3; i++) {
        char a = d->ext[i];
        char b;
        if (!ee && ext[i] != '\0') { b = ext[i]; } else { ee = 1; b = ' '; }
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (a != b) return 0;
    }
    return 1;
}

int fat32_find_file(const char* name, const char* ext,
                    uint32_t* out_cluster, uint32_t* out_size) {
    if (!fat32_ready) return 0;

    uint32_t cluster = fat32_root_cluster;
    void* p = pmm_alloc_page();
    uint8_t* buf = (uint8_t*)((uint64_t)p + HHDM_OFFSET);

    while (cluster < 0x0FFFFFF8) {
        if (!fat32_read_cluster(cluster, buf)) { pmm_free_page(p); return 0; }

        int epc = (int)(fat32_cluster_bytes / 32);
        fat32_dirent_t* dir = (fat32_dirent_t*)buf;

        for (int i = 0; i < epc; i++) {
            if (dir[i].name[0] == 0x00) { pmm_free_page(p); return 0; }
            if (dir[i].name[0] == 0xE5) continue;
            if (dir[i].attr == 0x0F)     continue;

            if (fat32_name_cmp(&dir[i], name, ext)) {
                *out_cluster = ((uint32_t)dir[i].fst_clus_hi << 16) | dir[i].fst_clus_lo;
                *out_size = dir[i].file_size;
                write_serial("[FS] Found: cluster=");
                write_serial_hex(*out_cluster);
                write_serial(" size=");
                write_serial_hex(*out_size);
                write_serial("\n");
                pmm_free_page(p);
                return 1;
            }
        }
        cluster = fat32_next_cluster(cluster);
    }
    pmm_free_page(p);
    return 0;
}

uint32_t fat32_read_file(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    if (!fat32_ready) return 0;

    uint32_t cluster = start_cluster;
    uint32_t done = 0;

    void* tp = pmm_alloc_page();
    uint8_t* tmp = (uint8_t*)((uint64_t)tp + HHDM_OFFSET);

    while (cluster < 0x0FFFFFF8 && done < file_size) {
        if (!fat32_read_cluster(cluster, tmp)) {
            write_serial("[FS] Cluster read fail\n");
            pmm_free_page(tp);
            return 0;
        }

        uint32_t to_copy = fat32_cluster_bytes;
        if (done + to_copy > file_size) to_copy = file_size - done;

        memcpy(out + done, tmp, to_copy);

        done += to_copy;
        cluster = fat32_next_cluster(cluster);
    }

    pmm_free_page(tp);
    return done;
}

void fat32_list_root() {
    if (!fat32_ready) return;

    uint32_t cluster = fat32_root_cluster;
    void* p = pmm_alloc_page();
    uint8_t* buf = (uint8_t*)((uint64_t)p + HHDM_OFFSET);

    write_serial("[FS] Root directory:\n");

    while (cluster < 0x0FFFFFF8) {
        if (!fat32_read_cluster(cluster, buf)) break;

        int epc = (int)(fat32_cluster_bytes / 32);
        fat32_dirent_t* dir = (fat32_dirent_t*)buf;

        for (int i = 0; i < epc; i++) {
            if (dir[i].name[0] == 0x00) goto list_done;
            if (dir[i].name[0] == 0xE5) continue;
            if (dir[i].attr == 0x0F) continue;

            write_serial("  ");
            for (int j = 0; j < 8; j++) {
                char c = dir[i].name[j];
                if (c == ' ') break;
                write_serial_char(c);
            }
            if (dir[i].ext[0] != ' ') {
                write_serial(".");
                for (int j = 0; j < 3; j++) {
                    char c = dir[i].ext[j];
                    if (c == ' ') break;
                    write_serial_char(c);
                }
            }
            if (dir[i].attr & 0x10) {
                write_serial(" <DIR>");
            } else {
                write_serial(" size=");
                write_serial_hex(dir[i].file_size);
            }
            write_serial("\n");
        }
        cluster = fat32_next_cluster(cluster);
    }
list_done:
    pmm_free_page(p);
}


// Call cb for every live short-name entry in the root directory.
// Returns 0 if the file system is not ready, 1 otherwise.
int fat32_for_each_root_entry(void (*cb)(const fat32_dirent_t* entry, void* ctx), void* ctx) {
    if (!fat32_ready) return 0;

    uint32_t cluster = fat32_root_cluster;
    void* p = pmm_alloc_page();
    if (!p) return 0;
    uint8_t* buf = (uint8_t*)((uint64_t)p + HHDM_OFFSET);

    while (cluster < 0x0FFFFFF8) {
        if (!fat32_read_cluster(cluster, buf)) break;

        int epc = (int)(fat32_cluster_bytes / 32);
        fat32_dirent_t* dir = (fat32_dirent_t*)buf;

        for (int i = 0; i < epc; i++) {
            if (dir[i].name[0] == 0x00) goto walk_done;
            if (dir[i].name[0] == 0xE5) continue;
            if (dir[i].attr == 0x0F) continue;   // long file name entry
            if (dir[i].attr & 0x08) continue;    // volume label
            cb(&dir[i], ctx);
        }
        cluster = fat32_next_cluster(cluster);
    }
walk_done:
    pmm_free_page(p);
    return 1;
}
