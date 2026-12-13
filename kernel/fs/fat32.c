#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "console.h"
#include "kstring.h"
#include "mm.h"
#include "ahci.h"
#include "fat32.h"
#include "bcache.h"
#include "spinlock.h"
#include "rtc.h"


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
static uint32_t fat32_fat_size = 0;      // sectors per FAT
static uint32_t fat32_num_fats = 0;
static uint32_t fat32_clusters = 0;      // highest cluster number + 1
static uint64_t fat32_fsinfo_lba = 0;

// Writers take fs_lock and keep fs_seq odd while they change directory or
// FAT sectors in the sector cache. Readers take no lock: a lookup that saw
// fs_seq change under it looks again.
static spinlock_t fs_lock = SPINLOCK_INIT;
static volatile uint32_t fs_seq;

static uint64_t cluster_to_lba(uint32_t cluster) {
    return fat32_data_lba + (uint64_t)(cluster - 2) * fat32_spc;
}

// FAT sectors come from the lock-free sector cache, so walking a cluster
// chain is memory reads after the first time
static uint32_t fat32_next_cluster(uint32_t cluster) {
    uint32_t fat_offset = cluster * 4;
    uint32_t fat_sector = fat32_fat_lba + (fat_offset / 512);
    uint32_t entry_index = (fat_offset % 512) / 4;

    const uint8_t* s = bcache_sector(fat_sector);
    if (s) return ((const uint32_t*)s)[entry_index] & 0x0FFFFFFF;

    void* p = pmm_alloc_page();
    uint32_t* buf = (uint32_t*)((uint64_t)p + HHDM_OFFSET);
    uint32_t val = 0x0FFFFFFF;
    if (ahci_read(fat_sector, 1, (uint16_t*)buf)) val = buf[entry_index] & 0x0FFFFFFF;
    pmm_free_page(p);
    return val;
}

// Walk the root directory one sector at a time through the sector cache.
// cb returns 1 to stop the walk. Returns 0 if the walk could not read the
// disk, 1 otherwise.
static int walk_root(int (*cb)(fat32_dirent_t* d, void* ctx), void* ctx) {
    uint32_t cluster = fat32_root_cluster;
    void* tp = NULL;
    int ok = 1;
    while (cluster >= 2 && cluster < 0x0FFFFFF8) {
        uint64_t lba = cluster_to_lba(cluster);
        for (uint32_t s = 0; s < fat32_spc; s++) {
            fat32_dirent_t* dir = (fat32_dirent_t*)bcache_sector(lba + s);
            if (!dir) {
                if (!tp) tp = pmm_alloc_page();
                dir = (fat32_dirent_t*)((uint64_t)tp + HHDM_OFFSET);
                if (!tp || !ahci_read(lba + s, 1, (uint16_t*)dir)) { ok = 0; goto out; }
            }
            for (int i = 0; i < 16; i++) {
                if (dir[i].name[0] == 0x00) goto out;
                if (dir[i].name[0] == 0xE5) continue;
                if (dir[i].attr == 0x0F) continue;   // long file name entry
                if (cb(&dir[i], ctx)) goto out;
            }
        }
        cluster = fat32_next_cluster(cluster);
    }
out:
    if (tp) pmm_free_page(tp);
    return ok;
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
    fat32_fat_size = bpb->fat_size_32;
    fat32_num_fats = bpb->num_fats;
    fat32_fsinfo_lba = bpb->fs_info ? fat32_part_lba + bpb->fs_info : 0;
    {
        uint32_t data_sectors = bpb->total_sectors_32 -
                                (fat32_data_lba - (uint32_t)fat32_part_lba);
        uint32_t n = data_sectors / fat32_spc + 2;
        uint32_t fat_entries = fat32_fat_size * 128;
        fat32_clusters = n < fat_entries ? n : fat_entries;
    }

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

struct find_ctx { const char* name; const char* ext; uint32_t cluster, size; uint8_t attr; int found; };

static int find_cb(fat32_dirent_t* d, void* c) {
    struct find_ctx* f = (struct find_ctx*)c;
    if (!fat32_name_cmp(d, f->name, f->ext)) return 0;
    f->cluster = ((uint32_t)d->fst_clus_hi << 16) | d->fst_clus_lo;
    f->size = d->file_size;
    f->attr = d->attr;
    f->found = 1;
    return 1;
}

int fat32_find_file(const char* name, const char* ext,
                    uint32_t* out_cluster, uint32_t* out_size) {
    uint8_t attr;
    return fat32_stat(name, ext, out_cluster, out_size, &attr);
}

int fat32_stat(const char* name, const char* ext,
               uint32_t* out_cluster, uint32_t* out_size, uint8_t* out_attr) {
    if (!fat32_ready) return 0;
    struct find_ctx f;
    for (;;) {
        uint32_t seq = __atomic_load_n(&fs_seq, __ATOMIC_ACQUIRE);
        if (seq & 1) { __asm__ volatile("pause"); continue; }
        f = (struct find_ctx){ name, ext, 0, 0, 0, 0 };
        walk_root(find_cb, &f);
        if (__atomic_load_n(&fs_seq, __ATOMIC_ACQUIRE) == seq) break;
    }
    if (!f.found || (f.attr & 0x18)) return 0;   // not a directory or the label
    *out_cluster = f.cluster;
    *out_size = f.size;
    *out_attr = f.attr;
    return 1;
}

// Read a whole file into whole pages (phys[i] is page i of the file, the
// tail of the last page is zeroed). Runs of sectors that sit next to each
// other on the disk and in the same page go to the disk as one command, so a
// file on unfragmented clusters costs one command per page.
int fat32_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys) {
    if (!fat32_ready) return 0;
    uint32_t sectors = (file_size + 511) / 512;
    uint32_t cluster = start_cluster;
    uint64_t run_lba = 0;
    uint32_t run_n = 0;
    uint8_t* run_dst = NULL;
    for (uint32_t k = 0; k < sectors; k++) {
        if (k && k % fat32_spc == 0) cluster = fat32_next_cluster(cluster);
        if (cluster < 2 || cluster >= 0x0FFFFFF8) return 0;
        uint64_t lba = cluster_to_lba(cluster) + k % fat32_spc;
        uint8_t* dst = (uint8_t*)(phys[k / 8] + HHDM_OFFSET) + (k % 8) * 512;
        if (run_n && k % 8 != 0 && lba == run_lba + run_n) {
            run_n++;
            continue;
        }
        if (run_n && !ahci_read(run_lba, run_n, (uint16_t*)run_dst)) return 0;
        run_lba = lba; run_n = 1; run_dst = dst;
    }
    if (run_n && !ahci_read(run_lba, run_n, (uint16_t*)run_dst)) return 0;
    uint32_t tail = file_size % 4096;
    if (tail) memset((uint8_t*)(phys[(file_size - 1) / 4096] + HHDM_OFFSET) + tail, 0, 4096 - tail);
    return 1;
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

static int list_cb(fat32_dirent_t* d, void* ctx) {
    (void)ctx;
    write_serial("  ");
    for (int j = 0; j < 8; j++) {
        char c = d->name[j];
        if (c == ' ') break;
        write_serial_char(c);
    }
    if (d->ext[0] != ' ') {
        write_serial(".");
        for (int j = 0; j < 3; j++) {
            char c = d->ext[j];
            if (c == ' ') break;
            write_serial_char(c);
        }
    }
    if (d->attr & 0x10) {
        write_serial(" <DIR>");
    } else {
        write_serial(" size=");
        write_serial_hex(d->file_size);
    }
    write_serial("\n");
    return 0;
}

void fat32_list_root() {
    if (!fat32_ready) return;
    write_serial("[FS] Root directory:\n");
    walk_root(list_cb, NULL);
}

// Call cb for every live short-name entry in the root directory.
// Returns 0 if the file system is not ready, 1 otherwise.
struct each_ctx { void (*cb)(const fat32_dirent_t* entry, void* ctx); void* ctx; };

static int each_cb(fat32_dirent_t* d, void* c) {
    struct each_ctx* e = (struct each_ctx*)c;
    if (!(d->attr & 0x08)) e->cb(d, e->ctx);   // skip the volume label
    return 0;
}

int fat32_for_each_root_entry(void (*cb)(const fat32_dirent_t* entry, void* ctx), void* ctx) {
    if (!fat32_ready) return 0;
    struct each_ctx e = { cb, ctx };
    walk_root(each_cb, &e);
    return 1;
}

// --- Writing ------------------------------------------------------------
// Copy-on-write Hop: a file is never changed where it lies. A write puts
// the new contents in fresh clusters, links them in both FATs, then points
// the directory entry at them, and only then frees the old clusters. A
// program that still has the old file open, mapped or cached keeps reading
// the old clusters, and a power cut at any point leaves the old file or the
// new one, never a mix (at worst some clusters stay marked used).
//
// Freed clusters go into a stale map, so the file cache never hands out a
// cached copy for a cluster number that now holds something else. The
// allocator moves forward through the disk and only wraps at the end, so a
// freed cluster is reused as late as possible.

#define FAT_EOC   0x0FFFFFFF
#define FAT_FREE  0

static uint8_t* stale_map;               // one bit per cluster
static uint32_t alloc_hint = 3;
static int64_t free_count = -1;          // counted on first need
uint64_t fat32_files_written, fat32_bytes_written, fat32_clusters_freed;

int fat32_cluster_stale(uint32_t c) {
    uint8_t* m = __atomic_load_n(&stale_map, __ATOMIC_ACQUIRE);
    if (!m || c >= fat32_clusters) return 0;
    return (__atomic_load_n(&m[c >> 3], __ATOMIC_RELAXED) >> (c & 7)) & 1;
}

static void mark_stale(uint32_t c) {
    if (!stale_map || c >= fat32_clusters) return;
    __atomic_or_fetch(&stale_map[c >> 3], (uint8_t)(1u << (c & 7)), __ATOMIC_RELEASE);
}

// The sector at lba, from the sector cache when it has room, otherwise
// read into scratch. Writers change it there and then write it back.
static uint8_t* sec_ref(uint64_t lba, uint8_t* scratch) {
    const uint8_t* c = bcache_sector(lba);
    if (c) return (uint8_t*)c;
    if (!ahci_read(lba, 1, (uint16_t*)scratch)) return NULL;
    return scratch;
}

static uint32_t fat_get_w(uint32_t c, uint8_t* scratch) {
    uint8_t* s = sec_ref(fat32_fat_lba + (c * 4) / 512, scratch);
    if (!s) return FAT_EOC;
    return ((uint32_t*)s)[(c * 4 % 512) / 4] & 0x0FFFFFFF;
}

// Set one FAT entry and write the sector to every FAT copy
static int fat_set(uint32_t c, uint32_t v, uint8_t* scratch) {
    uint32_t off = c * 4;
    uint64_t lba = fat32_fat_lba + off / 512;
    uint8_t* s = sec_ref(lba, scratch);
    if (!s) return 0;
    uint32_t* e = &((uint32_t*)s)[(off % 512) / 4];
    __atomic_store_n(e, (*e & 0xF0000000) | (v & 0x0FFFFFFF), __ATOMIC_RELEASE);
    for (uint32_t f = 0; f < fat32_num_fats; f++)
        if (!ahci_write(lba + (uint64_t)f * fat32_fat_size, 1, (const uint16_t*)s)) return 0;
    return 1;
}

static void count_free(uint8_t* scratch) {
    if (free_count >= 0) return;
    int64_t n = 0;
    for (uint32_t c = 2; c < fat32_clusters; c++)
        if (fat_get_w(c, scratch) == FAT_FREE) n++;
    free_count = n;
}

// Find n free clusters, link them into a chain and end it. Returns the
// first cluster, 0 if the disk is full. Nothing on the disk points at the
// chain yet.
static uint32_t alloc_chain(uint32_t n, uint8_t* scratch) {
    count_free(scratch);
    if (n == 0 || free_count < n) return 0;
    uint32_t first = 0, prev = 0, got = 0;
    uint32_t c = alloc_hint;
    for (uint32_t tried = 0; got < n && tried < fat32_clusters; tried++, c++) {
        if (c < 3 || c >= fat32_clusters) c = 3;
        if (fat_get_w(c, scratch) != FAT_FREE) continue;
        if (!fat_set(c, FAT_EOC, scratch)) return 0;
        if (prev) { if (!fat_set(prev, c, scratch)) return 0; }
        else first = c;
        prev = c;
        got++;
    }
    if (got < n) return 0;
    alloc_hint = c;
    free_count -= n;
    return first;
}

static void free_chain(uint32_t c, uint8_t* scratch) {
    uint32_t guard = 0;
    while (c >= 2 && c < 0x0FFFFFF8 && c < fat32_clusters && guard++ < fat32_clusters) {
        uint32_t next = fat_get_w(c, scratch);
        fat_set(c, FAT_FREE, scratch);
        mark_stale(c);
        free_count++;
        __atomic_add_fetch(&fat32_clusters_freed, 1, __ATOMIC_RELAXED);
        c = next;
    }
}

// Write len bytes of data into the chain at first, cluster by cluster,
// sending runs of neighbouring clusters (up to a page) as one command
static int write_chain(uint32_t first, const uint8_t* data, uint32_t len, uint8_t* page) {
    uint32_t sectors = (len + 511) / 512;
    uint32_t c = first;
    uint64_t run_lba = 0;
    uint32_t run_n = 0;
    for (uint32_t k = 0; k < sectors; k++) {
        if (k && k % fat32_spc == 0) c = fat32_next_cluster(c);
        if (c < 2 || c >= 0x0FFFFFF8) return 0;
        uint64_t lba = cluster_to_lba(c) + k % fat32_spc;
        if (run_n && (lba != run_lba + run_n || run_n == 7)) {
            if (!ahci_write(run_lba, run_n, (const uint16_t*)page)) return 0;
            run_n = 0;
        }
        if (!run_n) run_lba = lba;
        uint32_t off = k * 512;
        uint32_t n = len - off < 512 ? len - off : 512;
        memcpy(page + run_n * 512, data + off, n);
        if (n < 512) memset(page + run_n * 512 + n, 0, 512 - n);
        run_n++;
    }
    if (run_n && !ahci_write(run_lba, run_n, (const uint16_t*)page)) return 0;
    return 1;
}

// Where a name lives in the root directory
typedef struct {
    uint64_t lba;          // sector of the entry (0: not found)
    int index;             // entry within the sector
    uint64_t free_lba;     // first free slot seen (0: none)
    int free_index;
    int free_is_end;       // the free slot was the end marker
    uint32_t last_cluster; // last cluster of the root directory
} dir_pos_t;

static int dir_find(const char* name, const char* ext, dir_pos_t* pos, uint8_t* scratch) {
    pos->lba = 0;
    pos->free_lba = 0;
    uint32_t cluster = fat32_root_cluster;
    while (cluster >= 2 && cluster < 0x0FFFFFF8) {
        pos->last_cluster = cluster;
        uint64_t lba = cluster_to_lba(cluster);
        for (uint32_t s = 0; s < fat32_spc; s++) {
            fat32_dirent_t* d = (fat32_dirent_t*)sec_ref(lba + s, scratch);
            if (!d) return 0;
            for (int i = 0; i < 16; i++) {
                uint8_t c0 = d[i].name[0];
                if (c0 == 0x00 || c0 == 0xE5) {
                    if (!pos->free_lba) {
                        pos->free_lba = lba + s;
                        pos->free_index = i;
                        pos->free_is_end = c0 == 0x00;
                    }
                    if (c0 == 0x00) return 1;
                    continue;
                }
                if (d[i].attr == 0x0F || (d[i].attr & 0x18)) continue;
                if (fat32_name_cmp(&d[i], name, ext)) {
                    pos->lba = lba + s;
                    pos->index = i;
                    return 1;
                }
            }
        }
        cluster = fat_get_w(cluster, scratch);
    }
    return 1;
}

// One more (zeroed) cluster at the end of the root directory
static int dir_grow(dir_pos_t* pos, uint8_t* scratch) {
    uint32_t c = alloc_chain(1, scratch);
    if (!c) return 0;
    uint64_t lba = cluster_to_lba(c);
    for (uint32_t s = 0; s < fat32_spc; s++) {
        uint8_t* d = sec_ref(lba + s, scratch);
        if (!d) return 0;
        memset(d, 0, 512);
        if (!ahci_write(lba + s, 1, (const uint16_t*)d)) return 0;
    }
    if (!fat_set(pos->last_cluster, c, scratch)) return 0;
    pos->free_lba = lba;
    pos->free_index = 0;
    pos->free_is_end = 1;
    return 1;
}

static int name_ok(const char* name, const char* ext) {
    if (!name[0]) return 0;
    for (const char* p = name; *p; p++) {
        char ch = *p;
        int good = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                   (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '~';
        if (!good) return 0;
    }
    for (const char* p = ext; *p; p++) {
        char ch = *p;
        int good = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                   (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        if (!good) return 0;
    }
    return 1;
}

static void upcase_into(uint8_t* dst, const char* src, int n) {
    int i = 0;
    for (; i < n && src[i]; i++) {
        char ch = src[i];
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        dst[i] = (uint8_t)ch;
    }
    for (; i < n; i++) dst[i] = ' ';
}

static void begin_write(uint64_t* fl) {
    *fl = spin_lock_irqsave(&fs_lock);
    if (!stale_map) {
        uint32_t bytes = (fat32_clusters + 7) / 8;
        uint8_t* m = (uint8_t*)kmalloc(bytes);
        if (m) {
            memset(m, 0, bytes);
            __atomic_store_n(&stale_map, m, __ATOMIC_RELEASE);
        }
    }
    __atomic_add_fetch(&fs_seq, 1, __ATOMIC_ACQ_REL);   // odd: changing
}

static void end_write(uint64_t fl) {
    __atomic_add_fetch(&fs_seq, 1, __ATOMIC_ACQ_REL);   // even again
    spin_unlock_irqrestore(&fs_lock, fl);
}

static int entry_locked(const fat32_dirent_t* d, uint32_t flags) {
    if (flags & FSW_ROOT) return 0;
    return (d->attr & (FAT_ATTR_RO | FAT_ATTR_SYS)) != 0;
}

int fat32_write_file(const char* name, const char* ext,
                     const uint8_t* data, uint32_t len, uint32_t flags) {
    if (!fat32_ready) return FSE_IO;
    if (!name_ok(name, ext)) return FSE_NAME;
    if (len > FAT32_WRITE_MAX) return FSE_SPACE;

    void* pg = pmm_alloc_page();       // 7 sectors of data, 1 scratch sector
    if (!pg) return FSE_SPACE;
    uint8_t* page = (uint8_t*)((uint64_t)pg + HHDM_OFFSET);
    uint8_t* scratch = page + 7 * 512;
    uint8_t* joined = NULL;

    uint64_t fl;
    begin_write(&fl);
    int rc = FSE_IO;
    dir_pos_t pos;
    if (!dir_find(name, ext, &pos, scratch)) goto out;

    uint32_t old_cluster = 0, old_size = 0;
    uint8_t attr = (flags & FSW_ATTR_SET) ? (uint8_t)(flags >> 24) : FAT_ATTR_ARCHIVE;
    if (pos.lba) {
        uint8_t* es = sec_ref(pos.lba, scratch);
        if (!es) goto out;
        fat32_dirent_t* d = &((fat32_dirent_t*)es)[pos.index];
        if (entry_locked(d, flags)) { rc = FSE_PERM; goto out; }
        if (flags & FSW_EXCL) { rc = FSE_EXISTS; goto out; }
        old_cluster = ((uint32_t)d->fst_clus_hi << 16) | d->fst_clus_lo;
        old_size = d->file_size;
        if (!(flags & FSW_ATTR_SET)) attr = d->attr | FAT_ATTR_ARCHIVE;
    }

    // Appending writes the old contents and the new bytes to new clusters
    if ((flags & FSW_APPEND) && old_size) {
        if ((uint64_t)old_size + len > FAT32_WRITE_MAX) { rc = FSE_SPACE; goto out; }
        joined = (uint8_t*)kmalloc(old_size + len);
        if (!joined) { rc = FSE_SPACE; goto out; }
        if (fat32_read_file(old_cluster, old_size, joined) != old_size) goto out;
        memcpy(joined + old_size, data, len);
        data = joined;
        len += old_size;
    }

    uint32_t first = 0;
    if (len) {
        uint32_t n = (len + fat32_cluster_bytes - 1) / fat32_cluster_bytes;
        first = alloc_chain(n, scratch);
        if (!first) { rc = FSE_SPACE; goto out; }
        if (!write_chain(first, data, len, page)) goto out;
    }

    int fresh = !pos.lba;
    if (fresh) {
        if (!pos.free_lba && !dir_grow(&pos, scratch)) {
            if (first) free_chain(first, scratch);
            rc = FSE_SPACE;
            goto out;
        }
        pos.lba = pos.free_lba;
        pos.index = pos.free_index;
    }

    // From here on nothing else reads a sector, so the directory sector
    // stays in place (in the sector cache or in scratch) until it is written
    uint8_t* sec = sec_ref(pos.lba, scratch);
    if (!sec) goto out;
    fat32_dirent_t* d = &((fat32_dirent_t*)sec)[pos.index];
    if (fresh) {
        memset(d, 0, sizeof *d);
        upcase_into(d->name, name, 8);
        upcase_into(d->ext, ext, 3);
    }
    rtc_time_t now;
    rtc_read(&now);
    d->attr = attr;
    d->fst_clus_hi = (uint16_t)(first >> 16);
    d->fst_clus_lo = (uint16_t)first;
    d->file_size = len;
    d->wrt_date = d->lst_acc_date = rtc_fat_date(&now);
    d->wrt_time = rtc_fat_time(&now);
    if (!d->crt_date) { d->crt_date = d->wrt_date; d->crt_time = d->wrt_time; }
    if (!ahci_write(pos.lba, 1, (const uint16_t*)sec)) goto out;

    if (old_cluster) free_chain(old_cluster, scratch);
    __atomic_add_fetch(&fat32_files_written, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&fat32_bytes_written, len, __ATOMIC_RELAXED);
    rc = FSE_OK;
out:
    end_write(fl);
    if (joined) kfree(joined);
    pmm_free_page(pg);
    return rc;
}

int fat32_delete(const char* name, const char* ext, uint32_t flags) {
    if (!fat32_ready) return FSE_IO;
    void* pg = pmm_alloc_page();
    if (!pg) return FSE_SPACE;
    uint8_t* scratch = (uint8_t*)((uint64_t)pg + HHDM_OFFSET);
    uint64_t fl;
    begin_write(&fl);
    int rc = FSE_IO;
    dir_pos_t pos;
    if (!dir_find(name, ext, &pos, scratch)) goto out;
    if (!pos.lba) { rc = FSE_NOENT; goto out; }
    uint8_t* sec = sec_ref(pos.lba, scratch);
    if (!sec) goto out;
    fat32_dirent_t* d = (fat32_dirent_t*)sec;
    if (entry_locked(&d[pos.index], flags)) { rc = FSE_PERM; goto out; }
    uint32_t c = ((uint32_t)d[pos.index].fst_clus_hi << 16) | d[pos.index].fst_clus_lo;
    d[pos.index].name[0] = 0xE5;
    // Its long-name entries sit just before it
    for (int i = pos.index - 1; i >= 0 && d[i].attr == 0x0F; i--) d[i].name[0] = 0xE5;
    if (!ahci_write(pos.lba, 1, (const uint16_t*)sec)) goto out;
    if (c) free_chain(c, scratch);
    rc = FSE_OK;
out:
    end_write(fl);
    pmm_free_page(pg);
    return rc;
}

int fat32_set_attr(const char* name, const char* ext, uint8_t set, uint8_t clear) {
    if (!fat32_ready) return FSE_IO;
    void* pg = pmm_alloc_page();
    if (!pg) return FSE_SPACE;
    uint8_t* scratch = (uint8_t*)((uint64_t)pg + HHDM_OFFSET);
    uint64_t fl;
    begin_write(&fl);
    int rc = FSE_IO;
    dir_pos_t pos;
    if (!dir_find(name, ext, &pos, scratch)) goto out;
    if (!pos.lba) { rc = FSE_NOENT; goto out; }
    uint8_t* sec = sec_ref(pos.lba, scratch);
    if (!sec) goto out;
    fat32_dirent_t* d = &((fat32_dirent_t*)sec)[pos.index];
    uint8_t keep = FAT_ATTR_RO | FAT_ATTR_HIDDEN | FAT_ATTR_SYS | FAT_ATTR_ARCHIVE;
    d->attr = (uint8_t)((d->attr & ~(clear & keep)) | (set & keep));
    if (ahci_write(pos.lba, 1, (const uint16_t*)sec)) rc = FSE_OK;
out:
    end_write(fl);
    pmm_free_page(pg);
    return rc;
}

void fat32_space(uint64_t* free_bytes, uint64_t* total_bytes) {
    *free_bytes = *total_bytes = 0;
    if (!fat32_ready) return;
    if (free_count < 0) {
        void* pg = pmm_alloc_page();
        if (!pg) return;
        uint64_t fl = spin_lock_irqsave(&fs_lock);
        count_free((uint8_t*)((uint64_t)pg + HHDM_OFFSET));
        spin_unlock_irqrestore(&fs_lock, fl);
        pmm_free_page(pg);
    }
    *free_bytes = (uint64_t)free_count * fat32_cluster_bytes;
    *total_bytes = (uint64_t)(fat32_clusters - 2) * fat32_cluster_bytes;
}

// Split "dir/NAME.EXT" (only the root directory) into an 8.3 name.
// Returns 0 when the name does not fit.
int fat32_split_name(const char* path, char name[9], char ext[4]) {
    while (*path == '/' || *path == '\\') path++;
    int n = 0, e = 0;
    while (*path && *path != '.') {
        if (n >= 8) return 0;
        name[n++] = *path++;
    }
    name[n] = 0;
    if (*path == '.') {
        path++;
        while (*path) {
            if (e >= 3 || *path == '.') return 0;
            ext[e++] = *path++;
        }
    }
    ext[e] = 0;
    return n > 0;
}
