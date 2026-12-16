#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "console.h"
#include "kstring.h"
#include "mm.h"
#include "ahci.h"
#include "fat32.h"
#include "bcache.h"
#include "fcache.h"
#include "spinlock.h"
#include "rtc.h"
#include "smp.h"
#include "sched.h"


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

// Writers take the writer lock and keep fs_seq odd while they change
// directory or FAT sectors in the sector cache. Readers take no lock: a
// lookup that saw fs_seq change under it looks again.
//
// Writer Hop (26th stage): a program saving a file (inside a system call)
// holds the lock as a sleeper: its disk commands may give the core away
// while the disk works, and others that want the lock, or wait for fs_seq
// to settle, sleep until it is let go. Kernel code that cannot sleep (the
// shell runs inside the keyboard interrupt) holds it with interrupts off as
// before, spins while another core finishes, and gives up with FSE_BUSY
// when the holder is a sleeping program that only this core can wake.
#define FS_FREE   0
#define FS_SPIN   1      // held by code that cannot sleep, interrupts off
#define FS_SLEEPY 2      // held by a program that may sleep
#define FS_WAITERS 16
static volatile int fs_lock_state;
static process_t* volatile fs_holder;           // the sleepy holder
static process_t* volatile fs_waiters[FS_WAITERS];
static uint64_t fs_spin_flags;                  // the spinning holder's interrupt flag
static int fs_saved_sleep;                      // the sleepy holder's disk_sleep before
static volatile uint32_t fs_seq;
uint64_t fs_lock_sleeps;   // waits that slept, for `locks`
uint64_t fs_lock_busy;     // shell commands that found a sleeping holder

static inline uint64_t fs_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

// The current program, when it is inside a system call and so may sleep
static process_t* fs_sleeper(void) {
    if (!smp_percpu_ready) return NULL;
    process_t* p = current_process;
    return p && p->in_sys ? p : NULL;
}

// Wake everyone waiting for the lock (any core, any context)
static void fs_wake_waiters(void) {
    for (int i = 0; i < FS_WAITERS; i++) {
        if (!__atomic_load_n(&fs_waiters[i], __ATOMIC_RELAXED)) continue;
        process_t* w = __atomic_exchange_n(&fs_waiters[i], NULL, __ATOMIC_SEQ_CST);
        if (w) sched_wake(w);
    }
}

// Sleep until the lock is let go. The 2 ms limit is a backstop for a full
// waiter list; the release wakes everyone on it.
static void fs_doze(process_t* me) {
    __atomic_store_n(&me->wake_flag, 0, __ATOMIC_RELEASE);
    int slot = -1;
    for (int i = 0; i < FS_WAITERS && slot < 0; i++) {
        process_t* e = NULL;
        if (__atomic_compare_exchange_n(&fs_waiters[i], &e, me, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
            slot = i;
    }
    // Looked at again after joining: a release before this woke nobody
    if (__atomic_load_n(&fs_lock_state, __ATOMIC_SEQ_CST) != FS_FREE) {
        __atomic_add_fetch(&fs_lock_sleeps, 1, __ATOMIC_RELAXED);
        sched_wait(2);
    }
    if (slot >= 0) {
        process_t* e = me;
        __atomic_compare_exchange_n(&fs_waiters[slot], &e, NULL, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
    }
}

// For code that cannot sleep and finds the lock taken: 1 when waiting any
// longer could never end (a sleeping holder whose core is this one) or has
// gone on for 100 ms; *until starts at 0
static int fs_give_up(uint64_t* until) {
    if (__atomic_load_n(&fs_lock_state, __ATOMIC_ACQUIRE) != FS_SLEEPY) return 0;
    process_t* h = __atomic_load_n(&fs_holder, __ATOMIC_ACQUIRE);
    if (h && smp_percpu_ready && __atomic_load_n(&h->home, __ATOMIC_ACQUIRE) == this_cpu()->index)
        return 1;
    uint64_t now = fs_rdtsc();
    if (!*until) *until = now + 100ull * 3000000ull;   // about 100 ms at 3 GHz
    return now > *until;
}

// Take the lock: FS_SLEEPY or FS_SPIN by how it was taken, 0 when it can't
// be had here (only code that cannot sleep)
static int fs_lock(void) {
    process_t* me = fs_sleeper();
    if (me) {
        me->kill_hold++;           // a kill waits until the lock is let go
        for (;;) {
            int z = FS_FREE;
            if (__atomic_compare_exchange_n(&fs_lock_state, &z, FS_SLEEPY, 0,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
            fs_doze(me);
        }
        __atomic_store_n(&fs_holder, me, __ATOMIC_RELEASE);
        fs_saved_sleep = me->disk_sleep;
        me->disk_sleep = 1;        // its disk commands may sleep (ahci.c)
        return FS_SLEEPY;
    }
    uint64_t fl = irq_save();
    uint64_t until = 0;
    for (;;) {
        int z = FS_FREE;
        if (__atomic_compare_exchange_n(&fs_lock_state, &z, FS_SPIN, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
        if (fs_give_up(&until)) {
            irq_restore(fl);
            __atomic_add_fetch(&fs_lock_busy, 1, __ATOMIC_RELAXED);
            return 0;
        }
        __asm__ volatile("pause");
    }
    fs_spin_flags = fl;
    return FS_SPIN;
}

static void fs_unlock(int how) {
    if (how == FS_SLEEPY) {
        process_t* me = fs_holder;
        me->disk_sleep = fs_saved_sleep;
        __atomic_store_n(&fs_holder, NULL, __ATOMIC_RELEASE);
        __atomic_store_n(&fs_lock_state, FS_FREE, __ATOMIC_SEQ_CST);
        fs_wake_waiters();
        me->kill_hold--;
    } else {
        uint64_t fl = fs_spin_flags;
        __atomic_store_n(&fs_lock_state, FS_FREE, __ATOMIC_SEQ_CST);
        fs_wake_waiters();
        irq_restore(fl);
    }
}

// fs_seq is odd: a writer is busy. Sleep or spin until it may have
// finished; 0 when code that cannot sleep has to give up.
static int fs_wait_writer(uint64_t* until) {
    process_t* me = fs_sleeper();
    if (me) { fs_doze(me); return 1; }
    if (fs_give_up(until)) {
        __atomic_add_fetch(&fs_lock_busy, 1, __ATOMIC_RELAXED);
        return 0;
    }
    __asm__ volatile("pause");
    return 1;
}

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

// The entry and its first cluster's generation, read together: a writer
// that frees the cluster in between changes fs_seq, and the lookup repeats
int fat32_stat_gen(const char* name, const char* ext, uint32_t* out_cluster,
                   uint32_t* out_size, uint8_t* out_attr, uint8_t* out_gen) {
    if (!fat32_ready) return 0;
    struct find_ctx f;
    uint8_t gen = 0;
    uint64_t until = 0;
    for (;;) {
        uint32_t seq = __atomic_load_n(&fs_seq, __ATOMIC_ACQUIRE);
        if (seq & 1) {
            if (!fs_wait_writer(&until)) return 0;
            continue;
        }
        f = (struct find_ctx){ name, ext, 0, 0, 0, 0 };
        walk_root(find_cb, &f);
        // only open needs it (an extra load per lookup costs stat ~1 us in QEMU)
        gen = (out_gen && f.found) ? fat32_cluster_gen(f.cluster) : 0;
        if (__atomic_load_n(&fs_seq, __ATOMIC_ACQUIRE) == seq) break;
    }
    if (!f.found || (f.attr & 0x18)) return 0;   // not a directory or the label
    *out_cluster = f.cluster;
    *out_size = f.size;
    *out_attr = f.attr;
    if (out_gen) *out_gen = gen;
    return 1;
}

int fat32_stat(const char* name, const char* ext,
               uint32_t* out_cluster, uint32_t* out_size, uint8_t* out_attr) {
    return fat32_stat_gen(name, ext, out_cluster, out_size, out_attr, NULL);
}

// Sectors k0 .. k0+n-1 of a list of pages (sector k at phys[k / 8] +
// (k % 8) * 512) to or from the disk at lba, as one command with one piece
// per page touched
static int run_pages(uint64_t lba, uint32_t k0, uint32_t n, const uint64_t* phys, int write) {
    uint64_t pp[AHCI_MAX_PRD];
    uint32_t pb[AHCI_MAX_PRD];
    int np = 0;
    for (uint32_t k = k0; k < k0 + n;) {
        uint32_t take = 8 - k % 8;
        if (take > k0 + n - k) take = k0 + n - k;
        pp[np] = phys[k / 8] + (k % 8) * 512;
        pb[np] = take * 512;
        np++;
        k += take;
    }
    return ahci_rw_pieces(lba, n, pp, pb, np, write);
}

// Read a whole file into whole pages (phys[i] is page i of the file, the
// tail of the last page is zeroed). Sectors that sit next to each other on
// the disk go as one command across up to AHCI_MAX_PRD pages (224 KB), so
// a file on unfragmented clusters costs one command per 224 KB instead of
// one per page.
int fat32_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys) {
    if (!fat32_ready) return 0;
    uint32_t sectors = (file_size + 511) / 512;
    uint32_t cluster = start_cluster;
    uint64_t run_lba = 0;
    uint32_t run_n = 0, run_k0 = 0;
    for (uint32_t k = 0; k < sectors; k++) {
        if (k && k % fat32_spc == 0) cluster = fat32_next_cluster(cluster);
        if (cluster < 2 || cluster >= 0x0FFFFFF8) return 0;
        uint64_t lba = cluster_to_lba(cluster) + k % fat32_spc;
        if (run_n && lba == run_lba + run_n && k / 8 - run_k0 / 8 < AHCI_MAX_PRD) {
            run_n++;
            continue;
        }
        if (run_n && !run_pages(run_lba, run_k0, run_n, phys, 0)) return 0;
        run_lba = lba; run_n = 1; run_k0 = k;
    }
    if (run_n && !run_pages(run_lba, run_k0, run_n, phys, 0)) return 0;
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
// Each cluster has a generation that goes up when the cluster is freed, so
// the file cache (which knows a file by first cluster, size and generation)
// never hands out a cached copy for a cluster number that now holds
// something else, and files that land on reused clusters are cached like
// any other. The allocator moves forward through the disk and only wraps at
// the end, so a freed cluster is reused as late as possible.

#define FAT_EOC   0x0FFFFFFF
#define FAT_FREE  0

static uint8_t* gen_map;                 // one generation byte per cluster
static uint32_t alloc_hint = 3;
static int64_t free_count = -1;          // counted on first need
uint64_t fat32_files_written, fat32_bytes_written, fat32_clusters_freed;

uint8_t fat32_cluster_gen(uint32_t c) {
    uint8_t* m = __atomic_load_n(&gen_map, __ATOMIC_ACQUIRE);
    if (!m || c >= fat32_clusters) return 0;
    return __atomic_load_n(&m[c], __ATOMIC_ACQUIRE);
}

static void mark_stale(uint32_t c) {
    if (!gen_map || c >= fat32_clusters) return;
    __atomic_add_fetch(&gen_map[c], 1, __ATOMIC_RELEASE);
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

// Write-back for the FAT. Linking a 64 KB file used to write its FAT
// sector to both FAT copies once per entry it touched: 511 single-sector
// commands for 128 sectors of data. Now a change only marks the sector
// (which lives in the sector cache) dirty, and fat_flush writes each dirty
// sector once per copy, neighbours together in one command. Every writer
// flushes before the directory entry that points at a new chain goes out,
// and again before it lets go of fs_lock, so the disk never shows an entry
// pointing at a chain the FAT does not have yet.
#define FAT_DIRTY_MAX 256
static uint64_t fat_dirty[FAT_DIRTY_MAX];
static const uint8_t* fat_dirty_data[FAT_DIRTY_MAX];
static int fat_dirty_n;
uint64_t fat32_fat_marks, fat32_fat_sectors_out;   // for `df`

// buf: room for up to max_run sectors, to send neighbours in one command
static int fat_flush(uint8_t* buf, uint32_t max_run) {
    int n = fat_dirty_n, ok = 1;
    if (!n) return 1;
    // Sort by sector (insertion sort, at most FAT_DIRTY_MAX entries)
    for (int i = 1; i < n; i++) {
        uint64_t l = fat_dirty[i];
        const uint8_t* d = fat_dirty_data[i];
        int j = i - 1;
        while (j >= 0 && fat_dirty[j] > l) {
            fat_dirty[j + 1] = fat_dirty[j];
            fat_dirty_data[j + 1] = fat_dirty_data[j];
            j--;
        }
        fat_dirty[j + 1] = l;
        fat_dirty_data[j + 1] = d;
    }
    for (int i = 0; i < n && ok;) {
        uint32_t run = 1;
        while (i + (int)run < n && run < max_run && fat_dirty[i + run] == fat_dirty[i] + run) run++;
        for (uint32_t k = 0; k < run; k++) memcpy(buf + k * 512, fat_dirty_data[i + k], 512);
        for (uint32_t f = 0; f < fat32_num_fats && ok; f++)
            ok = ahci_write(fat_dirty[i] + (uint64_t)f * fat32_fat_size, run, (const uint16_t*)buf);
        __atomic_add_fetch(&fat32_fat_sectors_out, (uint64_t)run * fat32_num_fats, __ATOMIC_RELAXED);
        i += (int)run;
    }
    fat_dirty_n = 0;
    return ok;
}

// Put a cached FAT sector on the dirty list (once). 0 on a disk error.
static int fat_mark(uint64_t lba, const uint8_t* s, uint8_t* scratch) {
    for (int i = 0; i < fat_dirty_n; i++) if (fat_dirty[i] == lba) return 1;
    if (fat_dirty_n == FAT_DIRTY_MAX && !fat_flush(scratch, 1)) return 0;
    fat_dirty[fat_dirty_n] = lba;
    fat_dirty_data[fat_dirty_n] = s;
    fat_dirty_n++;
    return 1;
}

// Set one FAT entry. A sector in the sector cache waits in the dirty list;
// one that only exists in scratch (cache full) goes to every FAT copy now.
static int fat_set(uint32_t c, uint32_t v, uint8_t* scratch) {
    uint32_t off = c * 4;
    uint64_t lba = fat32_fat_lba + off / 512;
    uint8_t* s = sec_ref(lba, scratch);
    if (!s) return 0;
    uint32_t* e = &((uint32_t*)s)[(off % 512) / 4];
    __atomic_store_n(e, (*e & 0xF0000000) | (v & 0x0FFFFFFF), __ATOMIC_RELEASE);
    __atomic_add_fetch(&fat32_fat_marks, 1, __ATOMIC_RELAXED);
    // A full list goes out one sector at a time (scratch is free here, the
    // entry above is already in the cached sector)
    if (s != scratch) return fat_mark(lba, s, scratch);
    for (uint32_t f = 0; f < fat32_num_fats; f++)
        if (!ahci_write(lba + (uint64_t)f * fat32_fat_size, 1, (const uint16_t*)s)) return 0;
    __atomic_add_fetch(&fat32_fat_sectors_out, fat32_num_fats, __ATOMIC_RELAXED);
    return 1;
}

// Count free clusters once, the first time a write needs to know. The FAT
// is read straight from the disk 8 sectors per command (a page at a time)
// instead of one sector per cache miss: 16 commands for a 64 MB disk's
// FAT instead of 128. Dirty FAT sectors are always flushed by the time a
// writer gets here, so the disk copy is current.
static void count_free(uint8_t* scratch) {
    if (free_count >= 0) return;
    void* pg = pmm_alloc_page();
    if (pg) {
        uint32_t* buf = (uint32_t*)((uint64_t)pg + HHDM_OFFSET);
        uint32_t per = 4096 / 4;                     // entries per page
        int64_t n = 0;
        int ok = 1;
        uint32_t lowest = 0;                         // first free cluster from 3
        for (uint32_t base = 0; ok && base < fat32_clusters; base += per) {
            uint32_t entries = fat32_clusters - base < per ? fat32_clusters - base : per;
            uint32_t secs = (entries * 4 + 511) / 512;
            ok = ahci_read(fat32_fat_lba + base / 128, secs, (uint16_t*)buf);
            for (uint32_t i = 0; ok && i < entries; i++) {
                uint32_t c = base + i;
                if (c >= 2 && (buf[i] & 0x0FFFFFFF) == FAT_FREE) {
                    n++;
                    if (!lowest && c >= 3) lowest = c;
                }
            }
        }
        pmm_free_page(pg);
        if (ok) {
            free_count = n;
            // The first search starts at the first free cluster instead of
            // walking (and caching) every full FAT sector before it
            if (lowest > alloc_hint) alloc_hint = lowest;
            return;
        }
    }
    // No page or a read failed: the old way, through the sector cache
    int64_t n = 0;
    for (uint32_t c = 2; c < fat32_clusters; c++)
        if (fat_get_w(c, scratch) == FAT_FREE) n++;
    free_count = n;
}

// Find n free clusters, link them into a chain and end it. Returns the
// first cluster, 0 if the disk is full. Nothing on the disk points at the
// chain yet.
//
// One FAT sector (128 entries) at a time: the sector is looked up and put
// on the dirty list once, and the entries are found and linked in place.
// Per entry that was three sector-cache lookups and two dirty-list scans
// (a 4 MB file on 512-byte clusters is 8192 entries). A sector only in
// scratch (the cache is full) goes entry by entry the old way.
#define FAT_PER_SEC 128
static uint32_t alloc_chain(uint32_t n, uint8_t* scratch) {
    count_free(scratch);
    if (n == 0 || free_count < n) return 0;
    uint32_t first = 0, prev = 0, got = 0;
    uint32_t c = alloc_hint;
    uint32_t tried = 0;
    while (got < n && tried < fat32_clusters) {
        if (c < 3 || c >= fat32_clusters) c = 3;
        uint64_t lba = fat32_fat_lba + c / FAT_PER_SEC;
        uint8_t* sec = sec_ref(lba, scratch);
        if (!sec) return 0;
        if (sec == scratch) {                  // the old way, this one entry
            if (fat_get_w(c, scratch) == FAT_FREE) {
                if (!fat_set(c, FAT_EOC, scratch)) return 0;
                if (prev) { if (!fat_set(prev, c, scratch)) return 0; }
                else first = c;
                prev = c;
                got++;
            }
            c++; tried++;
            continue;
        }
        uint32_t* e = (uint32_t*)sec;
        uint32_t end = (c / FAT_PER_SEC + 1) * FAT_PER_SEC;
        if (end > fat32_clusters) end = fat32_clusters;
        int changed = 0;
        for (; c < end && got < n; c++, tried++) {
            uint32_t* x = &e[c % FAT_PER_SEC];
            uint32_t v = *x;
            if ((v & 0x0FFFFFFF) != FAT_FREE) continue;
            __atomic_store_n(x, (v & 0xF0000000) | FAT_EOC, __ATOMIC_RELEASE);
            if (!prev) first = c;
            else if (prev / FAT_PER_SEC == c / FAT_PER_SEC) {
                uint32_t* y = &e[prev % FAT_PER_SEC];
                __atomic_store_n(y, (*y & 0xF0000000) | c, __ATOMIC_RELEASE);
            } else if (!fat_set(prev, c, scratch)) return 0;   // the sector before
            prev = c;
            got++;
            changed = 1;
            __atomic_add_fetch(&fat32_fat_marks, 1, __ATOMIC_RELAXED);
        }
        if (changed && !fat_mark(lba, sec, scratch)) return 0;
    }
    if (got < n) return 0;
    alloc_hint = c;
    free_count -= n;
    return first;
}

// Free a chain, a FAT sector at a time while it stays in one sector
static void free_chain(uint32_t c, uint8_t* scratch) {
    uint32_t guard = 0;
    uint32_t first = c;
    while (c >= 2 && c < 0x0FFFFFF8 && c < fat32_clusters && guard < fat32_clusters) {
        uint64_t lba = fat32_fat_lba + c / FAT_PER_SEC;
        uint8_t* sec = sec_ref(lba, scratch);
        if (!sec) return;
        if (sec == scratch) {                  // the old way, this one entry
            uint32_t next = fat_get_w(c, scratch);
            fat_set(c, FAT_FREE, scratch);
            mark_stale(c);
            free_count++;
            guard++;
            __atomic_add_fetch(&fat32_clusters_freed, 1, __ATOMIC_RELAXED);
            c = next;
            continue;
        }
        uint32_t* e = (uint32_t*)sec;
        uint32_t here = c / FAT_PER_SEC, freed = 0;
        do {
            uint32_t* x = &e[c % FAT_PER_SEC];
            uint32_t v = *x;
            __atomic_store_n(x, v & 0xF0000000, __ATOMIC_RELEASE);
            mark_stale(c);
            freed++;
            guard++;
            c = v & 0x0FFFFFFF;
        } while (c >= 2 && c < 0x0FFFFFF8 && c < fat32_clusters && guard < fat32_clusters &&
                 c / FAT_PER_SEC == here);
        free_count += freed;
        __atomic_add_fetch(&fat32_clusters_freed, freed, __ATOMIC_RELAXED);
        __atomic_add_fetch(&fat32_fat_marks, freed, __ATOMIC_RELAXED);
        if (!fat_mark(lba, sec, scratch)) break;
    }
    // generations moved on above: no one can look the file up any more
    fcache_forget_cluster(first);
}

// Write len bytes of data into the chain at first, the old way: the bytes
// are copied into up to AHCI_MAX_PRD staging pages, and each run of
// neighbouring sectors goes to the disk as one command. page is the
// fallback stage (7 sectors) when no extra pages are free.
static int write_chain_staged(uint32_t first, const uint8_t* data, uint32_t len, uint8_t* page) {
    uint64_t stage[AHCI_MAX_PRD];
    int pages = 0;
    while (pages < AHCI_MAX_PRD) {
        void* p = pmm_alloc_page();
        if (!p) break;
        stage[pages++] = (uint64_t)p;
    }
    uint32_t cap = pages ? (uint32_t)pages * 8 : 7;
    if (!pages) stage[0] = (uint64_t)page - HHDM_OFFSET;
    int ok = 1;
    uint32_t sectors = (len + 511) / 512;
    uint32_t c = first;
    uint64_t run_lba = 0;
    uint32_t run_n = 0;
    for (uint32_t k = 0; k < sectors && ok; k++) {
        if (k && k % fat32_spc == 0) c = fat32_next_cluster(c);
        if (c < 2 || c >= 0x0FFFFFF8) { ok = 0; break; }
        uint64_t lba = cluster_to_lba(c) + k % fat32_spc;
        if (run_n && (lba != run_lba + run_n || run_n == cap)) {
            ok = run_pages(run_lba, 0, run_n, stage, 1);
            run_n = 0;
        }
        if (!run_n) run_lba = lba;
        uint8_t* dst = (uint8_t*)(stage[run_n / 8] + HHDM_OFFSET) + (run_n % 8) * 512;
        uint32_t off = k * 512;
        uint32_t n = len - off < 512 ? len - off : 512;
        memcpy(dst, data + off, n);
        if (n < 512) memset(dst + n, 0, 512 - n);
        run_n++;
    }
    if (ok && run_n) ok = run_pages(run_lba, 0, run_n, stage, 1);
    for (int i = 0; i < pages; i++) pmm_free_page((void*)stage[i]);
    return ok;
}

// Pieces of one command being built straight from the caller's memory
struct wcmd {
    uint64_t lba;
    uint32_t n;                      // sectors so far
    int np;
    uint64_t pp[AHCI_MAX_PRD];
    uint32_t pb[AHCI_MAX_PRD];
};

static int wcmd_flush(struct wcmd* w) {
    int ok = !w->n || ahci_rw_pieces(w->lba, w->n, w->pp, w->pb, w->np, 1);
    w->n = 0;
    w->np = 0;
    return ok;
}

// Add len bytes at kernel address v (a whole number of sectors overall) to
// the command; 0 when it would not fit (caller flushes and retries), -1 when
// an address has no page behind it
static int wcmd_add(struct wcmd* w, uint64_t v, uint32_t len) {
    struct wcmd save = *w;           // all or nothing
    while (len) {
        uint32_t in_page = 4096 - (uint32_t)(v & 4095);
        uint32_t take = len < in_page ? len : in_page;
        uint64_t p = vmm_kernel_phys(v);
        if (!p) return -1;
        if (w->np && w->pp[w->np - 1] + w->pb[w->np - 1] == p && w->pb[w->np - 1] + take <= (4u << 20)) {
            w->pb[w->np - 1] += take;
        } else {
            if (w->np == AHCI_MAX_PRD) { *w = save; return 0; }
            w->pp[w->np] = p;
            w->pb[w->np] = take;
            w->np++;
        }
        v += take;
        len -= take;
    }
    return 1;
}

// Write len bytes of data into the chain at first. The disk reads the bytes
// straight from data (DMA from its pages, no copy): each run of neighbouring
// sectors goes as one command of up to 4 MB, or AHCI_MAX_PRD pieces of
// memory. Only a last partial sector is copied, into page, to pad it with
// zeros. Falls back to the staged copy if data is not in plain kernel memory.
static int write_chain(uint32_t first, const uint8_t* data, uint32_t len, uint8_t* page) {
    if (((uint64_t)data & 1) || !vmm_kernel_phys((uint64_t)page))
        return write_chain_staged(first, data, len, page);
    static struct wcmd wc;           // writers hold the fs lock: one at a time
    struct wcmd* w = &wc;
    w->n = 0;
    w->np = 0;
    uint32_t sectors = (len + 511) / 512;
    uint32_t c = first;
    for (uint32_t k = 0; k < sectors; k++) {
        if (k && k % fat32_spc == 0) c = fat32_next_cluster(c);
        if (c < 2 || c >= 0x0FFFFFF8) return 0;
        uint64_t lba = cluster_to_lba(c) + k % fat32_spc;
        uint32_t off = k * 512;
        uint64_t v = (uint64_t)data + off;
        if (len - off < 512) {       // the tail: padded copy
            memset(page, 0, 512);
            memcpy(page, data + off, len - off);
            v = (uint64_t)page;
        }
        if (w->n && (lba != w->lba + w->n || w->n == 8192) && !wcmd_flush(w)) return 0;
        if (!w->n) w->lba = lba;
        int r = wcmd_add(w, v, 512);
        if (r == 0) {
            if (!wcmd_flush(w)) return 0;
            w->lba = lba;
            r = wcmd_add(w, v, 512);
        }
        if (r < 0) {                 // not plain memory after all: start over the old way
            w->n = 0;
            w->np = 0;
            return write_chain_staged(first, data, len, page);
        }
        w->n++;
    }
    return wcmd_flush(w);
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

// Returns how the lock was taken (for end_write), 0 when it can't be had
static int begin_write(void) {
    int how = fs_lock();
    if (!how) return 0;
    if (!gen_map) {
        uint8_t* m = (uint8_t*)kmalloc(fat32_clusters);
        if (m) {
            memset(m, 0, fat32_clusters);
            __atomic_store_n(&gen_map, m, __ATOMIC_RELEASE);
        }
    }
    __atomic_add_fetch(&fs_seq, 1, __ATOMIC_ACQ_REL);   // odd: changing
    return how;
}

static void end_write(int how) {
    __atomic_add_fetch(&fs_seq, 1, __ATOMIC_ACQ_REL);   // even again
    fs_unlock(how);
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

    int how = begin_write();
    if (!how) { pmm_free_page(pg); return FSE_BUSY; }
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

    // The new chain's FAT entries go out before the entry that points at it
    if (!fat_flush(page, 7)) goto out;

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
    // Keep the new contents in the file cache: reading back what was just
    // saved then needs no disk (as with any system's page cache)
    if (first) fcache_put_written(first, len, fat32_cluster_gen(first), data);
    __atomic_add_fetch(&fat32_files_written, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&fat32_bytes_written, len, __ATOMIC_RELAXED);
    rc = FSE_OK;
out:
    if (!fat_flush(page, 8) && rc == FSE_OK) rc = FSE_IO;
    end_write(how);
    if (joined) kfree(joined);
    pmm_free_page(pg);
    return rc;
}

int fat32_delete(const char* name, const char* ext, uint32_t flags) {
    if (!fat32_ready) return FSE_IO;
    void* pg = pmm_alloc_page();
    if (!pg) return FSE_SPACE;
    uint8_t* scratch = (uint8_t*)((uint64_t)pg + HHDM_OFFSET);
    int how = begin_write();
    if (!how) { pmm_free_page(pg); return FSE_BUSY; }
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
    if (!fat_flush(scratch, 8) && rc == FSE_OK) rc = FSE_IO;
    end_write(how);
    pmm_free_page(pg);
    return rc;
}

int fat32_set_attr(const char* name, const char* ext, uint8_t set, uint8_t clear) {
    if (!fat32_ready) return FSE_IO;
    void* pg = pmm_alloc_page();
    if (!pg) return FSE_SPACE;
    uint8_t* scratch = (uint8_t*)((uint64_t)pg + HHDM_OFFSET);
    int how = begin_write();
    if (!how) { pmm_free_page(pg); return FSE_BUSY; }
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
    end_write(how);
    pmm_free_page(pg);
    return rc;
}

void fat32_space(uint64_t* free_bytes, uint64_t* total_bytes) {
    *free_bytes = *total_bytes = 0;
    if (!fat32_ready) return;
    if (free_count < 0) {
        void* pg = pmm_alloc_page();
        if (!pg) return;
        int how = fs_lock();
        if (how) {
            count_free((uint8_t*)((uint64_t)pg + HHDM_OFFSET));
            fs_unlock(how);
        }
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
