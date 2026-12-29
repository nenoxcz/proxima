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
#include "fatname.h"
#include "px_cold.h"
#include "fcrypt.h"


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
static volatile uint32_t fs_seq __attribute__((aligned(64)));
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

static int fat32_read_cluster(uint32_t cluster, void* buf) {
    return ahci_read(cluster_to_lba(cluster), fat32_spc, (uint16_t*)buf);
}

PX_SIDE int fat32_init() {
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
    users_fs_ready();       // accounts known from the start (stage 54)
    return 1;
}

// Sectors k0 .. k0+n-1 of a list of pages (sector k at phys[k / 8] +
// (k % 8) * 512) to or from the disk at lba, as one command with one piece
// per page touched
static int run_pages(uint64_t lba, uint32_t k0, uint32_t n, const uint64_t* phys, int write,
                     ahci_batch_t* b) {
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
    if (b) return ahci_batch_read(b, lba, n, pp, pb, np);
    return ahci_rw_pieces(lba, n, pp, pb, np, write);
}

// Read a whole file into whole pages (phys[i] is page i of the file, the
// tail of the last page is zeroed). Sectors that sit next to each other on
// the disk go as one command across up to AHCI_MAX_PRD pages (224 KB), so
// a file on unfragmented clusters costs one command per 224 KB instead of
// one per page. The commands all go out before the first is waited for
// (Overlap Hop), so the drive works on them side by side.
int fat32_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys) {
    if (!fat32_ready) return 0;
    uint32_t sectors = (file_size + 511) / 512;
    uint32_t cluster = start_cluster;
    uint64_t run_lba = 0;
    uint32_t run_n = 0, run_k0 = 0;
    ahci_batch_t b;
    ahci_batch_init(&b);
    for (uint32_t k = 0; k < sectors; k++) {
        if (k && k % fat32_spc == 0) cluster = fat32_next_cluster(cluster);
        if (cluster < 2 || cluster >= 0x0FFFFFF8) { ahci_batch_wait(&b); return 0; }
        uint64_t lba = cluster_to_lba(cluster) + k % fat32_spc;
        if (run_n && lba == run_lba + run_n && k / 8 - run_k0 / 8 < AHCI_MAX_PRD) {
            run_n++;
            continue;
        }
        if (run_n && !run_pages(run_lba, run_k0, run_n, phys, 0, &b)) { ahci_batch_wait(&b); return 0; }
        run_lba = lba; run_n = 1; run_k0 = k;
    }
    if (run_n && !run_pages(run_lba, run_k0, run_n, phys, 0, &b)) { ahci_batch_wait(&b); return 0; }
    if (!ahci_batch_wait(&b)) return 0;
    uint32_t tail = file_size % 4096;
    if (tail) memset((uint8_t*)(phys[(file_size - 1) / 4096] + HHDM_OFFSET) + tail, 0, 4096 - tail);
    return 1;
}


// Stage 63: a whole file into a kernel buffer, straight from the disk into
// the buffer's own pages. Sectors next to each other on the disk go as one
// command whose pieces are the buffer's physical runs (up to AHCI_MAX_PRD of
// them, 8192 sectors), and every command goes out before the first is waited
// for, as fat32_read_pages does: before, each cluster was one command that
// was waited for and then copied (4 MB in about 9 MB/s under QEMU). A last
// partial sector comes through a spare page. A buffer the DMA can't use (odd
// address, or a page with no mapping) takes the old way.
static inline __attribute__((always_inline)) int rf_flush(ahci_batch_t* b, uint64_t lba, uint32_t n, const uint64_t* pp, const uint32_t* pb, int np) {
    return n == 0 || ahci_batch_read(b, lba, n, pp, pb, np);
}

// fat32_next_cluster, again here: one more caller makes the link-time
// inliner give it its own copy in .text, which moves the hot code after it
PX_LATE3 static uint32_t rf_next(uint32_t cluster) {
    uint32_t fat_offset = cluster * 4;
    uint32_t fat_sector = fat32_fat_lba + (fat_offset / 512);
    uint32_t entry_index = (fat_offset % 512) / 4;
    const uint8_t* s = bcache_sector(fat_sector);
    if (s) return ((const uint32_t*)s)[entry_index] & 0x0FFFFFFF;
    void* p = pmm_alloc_page();
    if (!p) return 0x0FFFFFFF;
    uint32_t* buf = (uint32_t*)((uint64_t)p + HHDM_OFFSET);
    uint32_t val = 0x0FFFFFFF;
    if (ahci_read(fat_sector, 1, (uint16_t*)buf)) val = buf[entry_index] & 0x0FFFFFFF;
    pmm_free_page(p);
    return val;
}

PX_LATE3 static uint32_t read_file_slow(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    uint32_t cluster = start_cluster, done = 0;
    void* tp = pmm_alloc_page();
    if (!tp) return 0;
    uint8_t* tmp = (uint8_t*)((uint64_t)tp + HHDM_OFFSET);
    while (cluster < 0x0FFFFFF8 && done < file_size) {
        if (!fat32_read_cluster(cluster, tmp)) {
            write_serial("[FS] Cluster read fail\n");   // in .rodata, where it was
            pmm_free_page(tp);
            return 0;
        }
        uint32_t to_copy = fat32_cluster_bytes;
        if (done + to_copy > file_size) to_copy = file_size - done;
        memcpy(out + done, tmp, to_copy);
        done += to_copy;
        cluster = rf_next(cluster);
    }
    pmm_free_page(tp);
    return done;
}

PX_LATE3 static uint32_t read_file_late(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    if (!fat32_ready) return 0;
    fat32_behind_wait(start_cluster);    // stage 64: a save of this file still behind goes out first
    if (((uint64_t)out & 1) || file_size == 0) return read_file_slow(start_cluster, file_size, out);
    uint32_t full = file_size / 512, tail = file_size % 512;
    uint64_t pp[AHCI_MAX_PRD];
    uint32_t pb[AHCI_MAX_PRD];
    int np = 0;
    uint64_t run_lba = 0, tail_lba = 0;
    uint32_t run_n = 0;
    uint64_t vpage = 1, ppage = 0;             // the last page looked up (1: none yet)
    uint32_t cluster = start_cluster;
    ahci_batch_t b;
    ahci_batch_init(&b);
    for (uint32_t k = 0; k < full + (tail ? 1 : 0); k++) {
        if (k && k % fat32_spc == 0) cluster = rf_next(cluster);
        if (cluster < 2 || cluster >= 0x0FFFFFF8) { ahci_batch_wait(&b); return 0; }
        uint64_t lba = cluster_to_lba(cluster) + k % fat32_spc;
        if (k == full) { tail_lba = lba; break; }
        // a new command when the disk run breaks or this one is full
        if (run_n && (lba != run_lba + run_n || run_n == 8192 || np > AHCI_MAX_PRD - 2)) {
            if (!rf_flush(&b, run_lba, run_n, pp, pb, np)) { ahci_batch_wait(&b); return 0; }
            run_n = 0; np = 0;
        }
        if (!run_n) run_lba = lba;
        // this sector's bytes in the buffer: one or two physical pieces
        uint64_t v = (uint64_t)out + (uint64_t)k * 512;
        for (uint32_t left = 512; left;) {
            uint64_t pg = v & ~0xFFFULL;
            if (pg != vpage) {
                vpage = pg;
                ppage = vmm_kernel_phys(pg);
                if (!ppage) { ahci_batch_wait(&b); return read_file_slow(start_cluster, file_size, out); }
            }
            uint32_t take = 4096 - (uint32_t)(v & 0xFFF);
            if (take > left) take = left;
            uint64_t ph = ppage + (v & 0xFFF);
            if (np && pp[np - 1] + pb[np - 1] == ph) pb[np - 1] += take;
            else { pp[np] = ph; pb[np] = take; np++; }
            v += take; left -= take;
        }
        run_n++;
    }
    if (!rf_flush(&b, run_lba, run_n, pp, pb, np)) { ahci_batch_wait(&b); return 0; }
    if (!ahci_batch_wait(&b)) return 0;
    if (tail) {
        void* tp = pmm_alloc_page();
        if (!tp) return 0;
        uint8_t* tmp = (uint8_t*)((uint64_t)tp + HHDM_OFFSET);
        int ok = ahci_read(tail_lba, 1, (uint16_t*)tmp);
        if (ok) memcpy(out + (uint64_t)full * 512, tmp, tail);
        pmm_free_page(tp);
        if (!ok) return 0;
    }
    return file_size;
}

// stage 63: the body is read_file_late (.pxl_text3); this stub keeps the old size here
PX_LATE3 static uint32_t read_file_dec(uint32_t start_cluster, uint32_t file_size, uint8_t* out);
__attribute__((noinline)) uint32_t fat32_read_file(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    PX_FILL(644);
    return read_file_dec(start_cluster, file_size, out);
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

// Close Hop: a save does not wait for its own data and FAT writes. The
// memory they are sent from (the program's buffer, handed over at close,
// and the call's work page) waits here until the writes have ended: the
// next drain frees it (a commit drains before any directory sector goes
// out, so the power-cut order of Order Hop stays as it was). A failed write
// that nobody waited for is kept for fsync and sync.
#define WPEND_MAX   64
#define WPEND_BYTES (32u << 20)
PX_BSS static void* wpend_pg[WPEND_MAX];
PX_BSS static void* wpend_buf[WPEND_MAX];
PX_BSS static int wpend_n;
PX_BSS static uint64_t wpend_bytes;
PX_BSS int fat32_wb_err;
PX_BSS uint64_t fat32_closes_quick;   // for `df`

PX_SIDE static void wpend_free(void) {
    for (int i = 0; i < wpend_n; i++) {
        pmm_free_page(wpend_pg[i]);
        if (wpend_buf[i]) kfree(wpend_buf[i]);
    }
    wpend_n = 0;
    wpend_bytes = 0;
}

// Every async write has ended (waiting for them): their memory goes back
PX_SIDE static int wdrain(void) {
    int ok = ahci_write_drain();
    if (!ok) fat32_wb_err = 1;
    if (wpend_n) wpend_free();
    return ok;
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

// Neighbouring dirty sectors go out as one command, straight from their
// sector cache memory (one piece per run of memory, up to AHCI_MAX_PRD), to
// every FAT copy at once without waiting (Overlap Hop): the plain write of
// the directory entry that comes after waits for them. buf and max_run are
// no longer needed (the sectors are not copied).
static int fat_flush(uint8_t* buf, uint32_t max_run) {
    (void)buf; (void)max_run;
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
        uint64_t pp[AHCI_MAX_PRD];
        uint32_t pb[AHCI_MAX_PRD];
        int np = 0;
        uint32_t run = 0;
        while (i + (int)run < n && (!run || fat_dirty[i + run] == fat_dirty[i] + run)) {
            uint64_t ph = (uint64_t)fat_dirty_data[i + run] - HHDM_OFFSET;
            if (np && pp[np - 1] + pb[np - 1] == ph) {
                pb[np - 1] += 512;
            } else {
                if (np == AHCI_MAX_PRD) break;
                pp[np] = ph;
                pb[np] = 512;
                np++;
            }
            run++;
        }
        for (uint32_t f = 0; f < fat32_num_fats && ok; f++)
            ok = ahci_write_async(fat_dirty[i] + (uint64_t)f * fat32_fat_size, run, pp, pb, np);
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
// is read straight from the disk into up to AHCI_MAX_PRD pages, one page a
// piece, so one command brings 448 sectors (57344 entries): 3 commands for
// a 64 MB disk's FAT instead of 124 a page at a time (the first save after
// start-up went from about 23 million cycles to about 12). Dirty FAT sectors
// are always flushed by the time a writer gets here, so the disk copy is
// current.
static void count_free(uint8_t* scratch) {
    if (free_count >= 0) return;
    uint64_t pp[AHCI_MAX_PRD];
    uint32_t pb[AHCI_MAX_PRD];
    int np = 0;
    while (np < AHCI_MAX_PRD) {
        void* p = pmm_alloc_page();
        if (!p) break;
        pp[np] = (uint64_t)p;
        pb[np] = 4096;
        np++;
    }
    if (np) {
        uint32_t per = (uint32_t)np * 1024;          // entries per command
        int64_t n = 0;
        int ok = 1;
        uint32_t lowest = 0;                         // first free cluster from 3
        for (uint32_t base = 0; ok && base < fat32_clusters; base += per) {
            uint32_t entries = fat32_clusters - base < per ? fat32_clusters - base : per;
            uint32_t secs = (entries * 4 + 511) / 512;
            int used = (int)((secs + 7) / 8);
            uint32_t last = pb[used - 1];
            pb[used - 1] = (secs - (uint32_t)(used - 1) * 8) * 512;   // a short last piece
            ok = ahci_rw_pieces(fat32_fat_lba + base / 128, secs, pp, pb, used, 0);
            pb[used - 1] = last;
            for (uint32_t i = 0; ok && i < entries; i++) {
                const uint32_t* e = (const uint32_t*)(pp[i / 1024] + HHDM_OFFSET);
                uint32_t c = base + i;
                if (c >= 2 && (e[i % 1024] & 0x0FFFFFFF) == FAT_FREE) {
                    n++;
                    if (!lowest && c >= 3) lowest = c;
                }
            }
        }
        for (int i = 0; i < np; i++) pmm_free_page((void*)pp[i]);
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
    // A free must not reach the disk inside a FAT write still in flight,
    // ahead of the entry that stops pointing at the chain
    wdrain();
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
            if (free_count >= 0) free_count++;   // not counted yet: the count will see it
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
        if (free_count >= 0) free_count += freed;
        __atomic_add_fetch(&fat32_clusters_freed, freed, __ATOMIC_RELAXED);
        __atomic_add_fetch(&fat32_fat_marks, freed, __ATOMIC_RELAXED);
        if (!fat_mark(lba, sec, scratch)) break;
    }
    // generations moved on above: no one can look the file up any more
    fcache_forget_cluster(first);
}

// Order Hop: directory entries without waiting, in an order a power cut
// cannot break.
//
// A drive with a write cache may lose any write that no FLUSH CACHE has
// covered yet, in any order. So a save's data and FAT entries (level 0) go
// out at once, without waiting, but a changed directory sector, the only
// thing that makes them reachable, stays in the sector cache on the hold list
// (readers see it there at once). A commit then writes, in this order:
//   level 0 finished, FLUSH; held sectors of level 1, FLUSH; level 2, FLUSH;
//   then the clusters of deleted or replaced files go back to the FAT, FLUSH.
// A cut at any point leaves the old entry or the new one, each pointing at a
// whole chain; at worst clusters nobody points at (fsck: lost clusters).
// Freed clusters are not handed out again before their entry is gone from
// the disk, so an old file's contents never change under its old entry.
// Level 2 is for a move: the new entry must not be on the disk while the old
// one still is (two entries on one chain), so the old one goes first.
// Commits run from core 0's idle loop once saves pause (COMMIT_QUIET_MS), at
// the next save after COMMIT_LATE_MS, when a list fills, on `sync` and before
// power-off and restart.
#define HOLD_MAX   64
#define PFREE_MAX  128
#define COMMIT_QUIET_MS 2
#define COMMIT_LATE_MS  1000
PX_BSS static uint64_t hold_lba[HOLD_MAX];
PX_BSS static const uint8_t* hold_data[HOLD_MAX];
PX_BSS static uint8_t hold_lvl[HOLD_MAX];
PX_BSS static int hold_n;
PX_BSS static uint32_t pfree[PFREE_MAX];
PX_BSS static int pfree_n;
PX_BSS volatile int fat32_commit_due;          // held sectors or frees wait
PX_BSS static uint64_t commit_first, commit_last;
PX_BSS static uint8_t* commit_page;
PX_BSS uint64_t fat32_commits, fat32_held_out;
// Names dropped since the last commit (two keys each: the name as given and
// the entry's 8.3 name). A new entry with one of them waits for a commit:
// else a power cut could keep the new entry and lose the drop, two files
// with one name.
#define GONE_MAX 256     // 128 names (a name and its 8.3 alias each)
PX_BSS static uint32_t gone_key[GONE_MAX];
PX_BSS static int gone_n;

static inline void commit_mark(void) {
    uint64_t now = fs_rdtsc();
    if (!fat32_commit_due) commit_first = now;
    commit_last = now;
    __atomic_store_n(&fat32_commit_due, 1, __ATOMIC_RELEASE);
}

// The held sectors of one level out, neighbours together, without waiting
PX_COLD static int held_out(int lvl) {
    int ok = 1;
    for (int i = 0; i < hold_n && ok;) {
        if (hold_lvl[i] != lvl) { i++; continue; }
        uint64_t pp[AHCI_MAX_PRD];
        uint32_t pb[AHCI_MAX_PRD];
        int np = 0, j = i;
        uint32_t run = 0;
        // hold_lba is kept sorted, so a run is consecutive entries
        while (j < hold_n && hold_lvl[j] == lvl && (!run || hold_lba[j] == hold_lba[i] + run)) {
            uint64_t ph = (uint64_t)hold_data[j] - HHDM_OFFSET;
            if (np && pp[np - 1] + pb[np - 1] == ph) pb[np - 1] += 512;
            else {
                if (np == AHCI_MAX_PRD) break;
                pp[np] = ph; pb[np] = 512; np++;
            }
            run++; j++;
        }
        ok = ahci_write_async(hold_lba[i], run, pp, pb, np);
        fat32_held_out += run;
        i = j;
    }
    return ok;
}

// Everything held goes to the disk, in order. The fs lock is held.
PX_LATE3 static int commit_run_late(void);
// stage 64: the body is commit_run_late (.pxl_text3); this stub keeps the old size here
PX_COLD static int commit_run(void) {
    PX_FILL(341);
    return commit_run_late();
}

// Before a directory sector at lba changes: put it on the hold list at level
// lvl (0: any level, for a sector whose order does not matter). Returns 1, 0
// on a disk error, or 2 when the sector is not in the sector cache (the
// caller then writes it itself with hold_sync after changing it).
PX_SIDE static int hold(uint64_t lba, const uint8_t* sec, int lvl, const uint8_t* scratch) {
    if (sec == scratch) return commit_run() ? 2 : 0;      // all before it is safe first
    int i = 0;
    while (i < hold_n && hold_lba[i] < lba) i++;
    if (i < hold_n && hold_lba[i] == lba) {
        if (!lvl || hold_lvl[i] == lvl) return 1;
        if (!commit_run()) return 0;                      // its order changes: earlier ones first
        i = 0;
    }
    if (!lvl) lvl = 1;
    if (hold_n == HOLD_MAX) {
        if (!commit_run()) return 0;
        i = 0;
    }
    while (i < hold_n && hold_lba[i] < lba) i++;
    for (int k = hold_n; k > i; k--) {
        hold_lba[k] = hold_lba[k - 1]; hold_data[k] = hold_data[k - 1]; hold_lvl[k] = hold_lvl[k - 1];
    }
    hold_lba[i] = lba; hold_data[i] = sec; hold_lvl[i] = (uint8_t)lvl;
    hold_n++;
    commit_mark();
    return 1;
}

// A sector that could not be held (the sector cache is full): written now,
// and made safe before anything that comes after it
PX_COLD static int hold_sync(uint64_t lba, const uint8_t* sec) {
    return ahci_write(lba, 1, (const uint16_t*)sec) && ahci_flush();
}

// The clusters of a chain that a directory entry stops pointing at go back
// to the FAT at the next commit, after the entry's change is on the disk.
// Lookups by cluster forget it now.
PX_SIDE static void free_later(uint32_t c) {
    uint32_t first = c, guard = 0;
    while (c >= 2 && c < 0x0FFFFFF8 && c < fat32_clusters && guard++ < fat32_clusters) {
        mark_stale(c);
        c = fat32_next_cluster(c);
    }
    fcache_forget_cluster(first);
    if (pfree_n == PFREE_MAX) commit_run();
    pfree[pfree_n++] = first;
    commit_mark();
}

static uint32_t name_hash(const fat_name_t* nm, uint32_t dir);
static uint32_t short_key(const uint8_t* s11, uint32_t dir) {
    uint32_t h = 0x811C9DC5u ^ (dir * 0x85EBCA6Bu) ^ 0x5BD1E995u;
    for (int i = 0; i < 11; i++) h = (h ^ s11[i]) * 16777619u;
    return h;
}

PX_SIDE static void gone_note(const fat_name_t* nm, const uint8_t* s11, uint32_t dir) {
    if (__builtin_expect(fcrypt_names, 0)) fcrypt_map_drop(dir, nm);   // stage 59: the home's map
    if (gone_n + 2 > GONE_MAX) commit_run();
    gone_key[gone_n++] = name_hash(nm, dir);
    gone_key[gone_n++] = short_key(s11, dir);
}

// Before a new entry: commit first when its name was dropped just now
PX_COLD static int gone_check(const fat_name_t* nm, const uint8_t* s11, uint32_t dir) {
    uint32_t a = name_hash(nm, dir), b = short_key(s11, dir);
    for (int i = 0; i < gone_n; i++)
        if (gone_key[i] == a || gone_key[i] == b) return commit_run();
    return 1;
}

// After a write call: commit now when the first change has waited too long
PX_COLD static int commit_late(void) {
    if (!tsc_per_ms || fs_rdtsc() - commit_first < COMMIT_LATE_MS * tsc_per_ms) return 1;
    return commit_run();
}

// Core 0's idle loop: commit once saves have paused. 1 if it ran.
PX_COLD int fat32_idle_commit(void) {
    if (!tsc_per_ms || fs_rdtsc() - commit_last < COMMIT_QUIET_MS * tsc_per_ms) return 0;
    if (__atomic_load_n(&fs_lock_state, __ATOMIC_RELAXED) != FS_FREE) return 0;
    uint64_t fl = irq_save();
    int z = FS_FREE;
    if (!__atomic_compare_exchange_n(&fs_lock_state, &z, FS_SPIN, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        irq_restore(fl);
        return 0;
    }
    fs_spin_flags = fl;
    if (fat32_commit_due) commit_run();
    fs_unlock(FS_SPIN);
    return 1;
}

// Stage 59: the home map is written from core 0's idle loop only when
// nobody holds the lock (a program's save would make it wait)
PX_COLD int fat32_lock_free(void) {
    return __atomic_load_n(&fs_lock_state, __ATOMIC_RELAXED) == FS_FREE;
}

// `sync`, power-off and restart: everything on the disk now
PX_COLD int fat32_sync(void) {
    if (!fat32_ready) return 1;
    int how = fs_lock();
    if (!how) return 0;
    int ok = commit_run();
    fs_unlock(how);
    return ok;
}

// fsync and fdatasync: every save so far is on the disk, safe from a power
// cut (a commit: data and FAT, a cache flush, then the held directory
// sectors in order, each followed by a flush). 0 when it fails or when a
// write that nobody waited for failed since the last fsync.
PX_COLD int fat32_fsync(void) {
    if (!fat32_ready) return 1;
    int how = fs_lock();
    if (!how) return 0;
    int ok = commit_run() && !fat32_wb_err;
    fat32_wb_err = 0;
    fs_unlock(how);
    return ok;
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
            ok = run_pages(run_lba, 0, run_n, stage, 1, NULL);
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
    if (ok && run_n) ok = run_pages(run_lba, 0, run_n, stage, 1, NULL);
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
    int ok = !w->n || ahci_write_async(w->lba, w->n, w->pp, w->pb, w->np);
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

// Returns how the lock was taken (for end_write), 0 when it can't be had
// Once, at the first save (cold, so the save's start stays small)
PX_COLD static void gen_map_make(void) {
    uint8_t* m = (uint8_t*)kmalloc(fat32_clusters);
    if (m) {
        memset(m, 0, fat32_clusters);
        __atomic_store_n(&gen_map, m, __ATOMIC_RELEASE);
    }
}

static int begin_write(void) {
    int how = fs_lock();
    if (!how) return 0;
    if (__builtin_expect(!gen_map, 0)) gen_map_make();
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


// --- Directories, paths and long names (33rd stage) ---------------------
// Paths name files in any directory ("/a/b/c.txt"); each part may be a
// long name (VFAT: UTF-16 entries in front of the 8.3 entry), matched
// without case like Windows. A lookup walks one directory per part through
// the sector cache, so a file in the root costs what it did before.
//
// Readers still take no lock: the whole walk repeats when fs_seq moved.

#define DIR_MAX_SLOTS 65536u           // FAT's limit for one directory
#define NEED_AUTO 0xFFFFFFFFu          // as many slots as the name needs

static uint32_t dir_per_cluster(void) { return fat32_cluster_bytes / 32; }
static int clus_ok(uint32_t c) { return c >= 2 && c < 0x0FFFFFF8 && c < fat32_clusters; }
static uint32_t ent_cluster(const fat32_dirent_t* d) {
    return ((uint32_t)d->fst_clus_hi << 16) | d->fst_clus_lo;
}
// A directory entry's cluster (cluster 0 in ".." means the root)
static uint32_t dir_cluster_of(const fat32_dirent_t* d) {
    uint32_t c = ent_cluster(d);
    return c ? c : fat32_root_cluster;
}

// Sector access for a walk: writers go through sec_ref and the FAT they are
// changing, readers through the sector cache and a page of their own
// Name cache entries a reader found and keeps until its read is known good
typedef struct { uint32_t hash, dir, lba_s, lba_f, slot, first_slot; uint8_t idx_s, idx_f; } ncpend_t;
#define NC_PEND 4
typedef struct { uint8_t* scratch; void* tp; uint32_t npend; ncpend_t pend[NC_PEND]; } dio_t;

static const uint8_t* dio_sector(dio_t* io, uint64_t lba) {
    if (io->scratch) return sec_ref(lba, io->scratch);
    const uint8_t* s = bcache_sector(lba);
    if (s) return s;
    if (!io->tp && !(io->tp = pmm_alloc_page())) return NULL;
    uint8_t* b = (uint8_t*)((uint64_t)io->tp + HHDM_OFFSET);
    return ahci_read(lba, 1, (uint16_t*)b) ? b : NULL;
}
static uint32_t dio_next(dio_t* io, uint32_t c) {
    return io->scratch ? fat_get_w(c, io->scratch) : fat32_next_cluster(c);
}
static void dio_done(dio_t* io) {
    if (io->tp) pmm_free_page(io->tp);
    io->tp = NULL;
}

typedef int (*slot_fn)(uint32_t slot, const fat32_dirent_t* e, void* ctx);

// Every slot of the directory at dir, in order (free and end slots too),
// until cb returns 1. *last: the cluster of the last slot given. 0 on a
// disk error.
static int dir_walk(uint32_t dir, dio_t* io, slot_fn cb, void* ctx, uint32_t* last) {
    uint32_t slot = 0, guard = 0, c = dir;
    while (clus_ok(c) && guard++ < fat32_clusters && slot < DIR_MAX_SLOTS) {
        if (last) *last = c;
        uint64_t lba = cluster_to_lba(c);
        for (uint32_t s = 0; s < fat32_spc; s++) {
            const fat32_dirent_t* d = (const fat32_dirent_t*)dio_sector(io, lba + s);
            if (!d) return 0;
            for (int i = 0; i < 16; i++, slot++)
                if (cb(slot, &d[i], ctx)) return 1;
        }
        c = dio_next(io, c);
    }
    return 1;
}

// Looking for one name in one directory, and (for a writer making a new
// entry) for room and for the alias numbers already taken
typedef struct {
    const fat_name_t* nm;
    uint32_t need;             // free slots wanted together (0: don't look)
    uint8_t full;              // keep going after a match
    uint8_t aliases;           // note alias numbers in used[]
    uint8_t found, run_found, ended;
    uint32_t slot, first_slot; // the match: its 8.3 entry and its first entry
    fat32_dirent_t ent;
    uint32_t run_start, run_len;   // free run (the first big enough, else the last)
    uint32_t end_slot;
    fat_lfn_match_t m;
    uint32_t lfn_start, cur_start, cur_len;
    uint8_t used[128];         // alias numbers 1..1023 (zeroed only when aliases)
} dsearch_t;

static void dsearch_init(dsearch_t* s, const fat_name_t* nm, uint32_t need, int full, int aliases) {
    s->nm = nm;
    s->need = need;
    s->full = (uint8_t)full;
    s->aliases = (uint8_t)aliases;
    s->found = s->run_found = s->ended = 0;
    s->m.active = 0;
    s->cur_len = 0;
    s->cur_start = 0;
    s->lfn_start = 0;
    if (aliases) memset(s->used, 0, sizeof s->used);
}

static int search_cb(uint32_t slot, const fat32_dirent_t* e, void* ctx) {
    dsearch_t* s = (dsearch_t*)ctx;
    uint8_t c0 = e->name[0];
    if (c0 == 0x00) {                    // the end: all slots after are free
        s->ended = 1;
        s->end_slot = slot;
        if (!s->cur_len) s->cur_start = slot;
        return 1;
    }
    if (c0 == 0xE5) {
        s->m.active = 0;
        // a free run stays in one sector when the entry fits in one (Order
        // Hop: one sector write is all of the entry or none of it)
        if (!(slot & 15) && s->need <= 16) s->cur_len = 0;
        if (!s->cur_len++) s->cur_start = slot;
        if (s->need && !s->run_found && s->cur_len >= s->need) {
            s->run_found = 1;
            s->run_start = s->cur_start;
            s->run_len = s->cur_len;
        }
        return 0;
    }
    s->cur_len = 0;
    if (e->attr == 0x0F) {
        if (c0 & 0x40) s->lfn_start = slot;
        fat_lfn_match_step(&s->m, (const uint8_t*)e, s->nm);
        return 0;
    }
    int r = s->m.active ? fat_lfn_match_end(&s->m, e->name) : 0;
    if (e->attr & 0x08) return 0;        // the volume label
    if (s->aliases) {
        uint32_t n = fat_alias_num(s->nm, e->name);
        if (n && n < 1024) s->used[n >> 3] |= (uint8_t)(1u << (n & 7));
    }
    if (s->found) return 0;
    if (r != 1) {                        // most entries differ in the first byte
        uint8_t k = c0, f0 = s->nm->fits83 ? s->nm->short11[0] : 0;
        if ((uint8_t)(k - 'a') < 26) k -= 32;
        else if (k == 0x05) k = 0xE5;
        if (k != f0 || !f0 || !fat_name_eq_short(s->nm, e->name)) return 0;
    }
    s->found = 1;
    s->slot = slot;
    s->first_slot = r ? s->lfn_start : slot;
    s->ent = *e;
    return !s->full;
}

// Name cache (like a dentry cache): (folder, name) -> where its entries
// are. Only a hint: every hit is checked against the entries themselves
// (the 8.3 name, or the whole long-name chain), so creating, deleting and
// saving files never has to touch it. dir_gen goes up when a folder is
// removed or moved, which drops every entry at once (a folder's clusters
// may then hold anything).
#define NC_SIZE 1024
typedef struct {
    uint32_t seq;                  // odd while being written
    uint32_t hash, dir, dgen;
    uint32_t lba_s, lba_f;         // sectors of the 8.3 entry and of the first long-name entry
    uint32_t slot, first_slot;
    uint8_t idx_s, idx_f;
} ncache_t;
static ncache_t ncache[NC_SIZE] __attribute__((aligned(64)));
static uint32_t dir_gen = 1;
static uint64_t nc_hits, nc_misses;

static void dir_gen_bump(void) { __atomic_add_fetch(&dir_gen, 1, __ATOMIC_RELEASE); }

static uint32_t name_hash(const fat_name_t* nm, uint32_t dir) {
    uint32_t h = 2166136261u ^ (dir * 0x9E3779B1u);
    for (int i = 0; i < nm->n; i++) {
        uint32_t c = nm->u[i];
        if (c - 'a' < 26u) c -= 32;        // the same folding the matching uses
        h = (h ^ c) * 16777619u;
    }
    return h;
}

// Is nm still at this place? Fills ent on yes.
static int nc_verify(const fat_name_t* nm, uint32_t lba_s, uint32_t idx_s, uint32_t lba_f,
                     uint32_t idx_f, dio_t* io, fat32_dirent_t* ent) {
    const fat32_dirent_t* d;
    if (lba_f == lba_s && idx_f == idx_s) {
        if (!(d = (const fat32_dirent_t*)dio_sector(io, lba_s))) return 0;
        const fat32_dirent_t* e = &d[idx_s];
        uint8_t c0 = e->name[0];
        if (c0 == 0 || c0 == 0xE5 || e->attr == 0x0F || (e->attr & 0x08)) return 0;
        if (!fat_name_eq_short(nm, e->name)) return 0;
        *ent = *e;
        return 1;
    }
    // The long-name chain, then its 8.3 entry (at most one sector further:
    // a chain is 21 entries at most). One sector at a time, because a
    // reader's sector buffer holds one.
    fat_lfn_match_t m;
    m.active = 0;
    if (!(d = (const fat32_dirent_t*)dio_sector(io, lba_f))) return 0;
    uint32_t stop = lba_f == lba_s ? idx_s : 16;
    if (idx_f >= stop) return 0;
    for (uint32_t i = idx_f; i < stop; i++) {
        if (d[i].attr != 0x0F || d[i].name[0] == 0xE5 || d[i].name[0] == 0) return 0;
        fat_lfn_match_step(&m, (const uint8_t*)&d[i], nm);
        if (!m.active) return 0;
    }
    if (lba_f != lba_s) {
        if (!(d = (const fat32_dirent_t*)dio_sector(io, lba_s))) return 0;
        for (uint32_t i = 0; i < idx_s; i++) {
            if (d[i].attr != 0x0F || d[i].name[0] == 0xE5 || d[i].name[0] == 0) return 0;
            fat_lfn_match_step(&m, (const uint8_t*)&d[i], nm);
            if (!m.active) return 0;
        }
    }
    const fat32_dirent_t* e = &d[idx_s];
    uint8_t c0 = e->name[0];
    if (c0 == 0 || c0 == 0xE5 || e->attr == 0x0F || (e->attr & 0x08)) return 0;
    if (fat_lfn_match_end(&m, e->name) != 1) return 0;
    *ent = *e;
    return 1;
}

// Called once a reader's lookup is known to have read a steady disk
static void nc_commit(dio_t* io, uint32_t dgen) {
    for (uint32_t k = 0; k < io->npend; k++) {
        const ncpend_t* p = &io->pend[k];
        ncache_t* ce = &ncache[p->hash & (NC_SIZE - 1)];
        uint32_t q = __atomic_load_n(&ce->seq, __ATOMIC_RELAXED);
        if ((q & 1) || !__atomic_compare_exchange_n(&ce->seq, &q, q + 1, 0, __ATOMIC_ACQ_REL,
                                                    __ATOMIC_RELAXED))
            continue;                      // someone else is writing it: skip
        ce->hash = p->hash;
        ce->dir = p->dir;
        ce->dgen = dgen;
        ce->lba_s = p->lba_s;
        ce->lba_f = p->lba_f;
        ce->slot = p->slot;
        ce->first_slot = p->first_slot;
        ce->idx_s = p->idx_s;
        ce->idx_f = p->idx_f;
        __atomic_store_n(&ce->seq, q + 2, __ATOMIC_RELEASE);
    }
    io->npend = 0;
}

void fat32_name_cache_stats(uint64_t* hits, uint64_t* misses) {
    *hits = nc_hits;
    *misses = nc_misses;
}

// A plain lookup (no room wanted, no aliases, stop at the match): the same
// answer as a walk with search_cb, in one tight loop with no call per slot.
// Readers try the name cache first.
static int dir_find_fast(uint32_t dir, dsearch_t* s, dio_t* io) {
    const fat_name_t* nm = s->nm;
    uint32_t h = 0;
    if (!io->scratch) {
        h = name_hash(nm, dir);
        ncache_t* ce = &ncache[h & (NC_SIZE - 1)];
        uint32_t q = __atomic_load_n(&ce->seq, __ATOMIC_ACQUIRE);
        if (!(q & 1) && ce->hash == h && ce->dir == dir &&
            ce->dgen == __atomic_load_n(&dir_gen, __ATOMIC_ACQUIRE)) {
            uint32_t ls = ce->lba_s, lf = ce->lba_f, is = ce->idx_s, i_f = ce->idx_f;
            uint32_t sl = ce->slot, fs = ce->first_slot;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&ce->seq, __ATOMIC_RELAXED) == q && is < 16 && i_f < 16 &&
                nc_verify(nm, ls, is, lf, i_f, io, &s->ent)) {
                s->found = 1;
                s->slot = sl;
                s->first_slot = fs;
                nc_hits++;
                return 1;
            }
        }
        nc_misses++;
    }
    uint8_t f0 = nm->fits83 ? nm->short11[0] : 0;   // 0: no 8.3 entry can match
    uint32_t slot = 0, guard = 0, c = dir;
    uint64_t lfn_lba = 0;
    uint32_t lfn_idx = 0;
    while (clus_ok(c) && guard++ < fat32_clusters && slot < DIR_MAX_SLOTS) {
        uint64_t lba = cluster_to_lba(c);
        for (uint32_t sc = 0; sc < fat32_spc; sc++) {
            const fat32_dirent_t* d = (const fat32_dirent_t*)dio_sector(io, lba + sc);
            if (!d) return 0;
            for (int i = 0; i < 16; i++, slot++) {
                const fat32_dirent_t* e = &d[i];
                uint8_t c0 = e->name[0];
                if (c0 == 0x00) { s->ended = 1; s->end_slot = slot; return 1; }
                if (c0 == 0xE5) { s->m.active = 0; continue; }
                if (e->attr == 0x0F) {
                    if (c0 & 0x40) { s->lfn_start = slot; lfn_lba = lba + sc; lfn_idx = (uint32_t)i; }
                    fat_lfn_match_step(&s->m, (const uint8_t*)e, nm);
                    continue;
                }
                int r = s->m.active ? fat_lfn_match_end(&s->m, e->name) : 0;
                if (e->attr & 0x08) continue;            // the volume label
                if (r != 1) {
                    uint8_t k = c0;
                    if ((uint8_t)(k - 'a') < 26) k -= 32;
                    else if (k == 0x05) k = 0xE5;
                    if (k != f0 || !f0 || !fat_name_eq_short(nm, e->name)) continue;
                }
                s->found = 1;
                s->slot = slot;
                s->first_slot = r == 1 ? s->lfn_start : slot;
                s->ent = *e;
                uint64_t lf = r == 1 ? lfn_lba : lba + sc;
                if (!io->scratch && io->npend < NC_PEND && lba + sc < 0xFFFFFFFFull && lf < 0xFFFFFFFFull) {
                    ncpend_t* p = &io->pend[io->npend++];
                    p->hash = h;
                    p->dir = dir;
                    p->lba_s = (uint32_t)(lba + sc);
                    p->idx_s = (uint8_t)i;
                    p->lba_f = (uint32_t)lf;
                    p->idx_f = (uint8_t)(r == 1 ? lfn_idx : (uint32_t)i);
                    p->slot = s->slot;
                    p->first_slot = s->first_slot;
                }
                return 1;
            }
        }
        c = dio_next(io, c);
    }
    return 1;
}

// Search directory dir. Writers (io->scratch) that want room also get the
// directory's last cluster and slot count, and run_start/run_len set to
// the run to use (it may need the directory to grow). 0 on a disk error.
static int dir_search(uint32_t dir, dsearch_t* s, dio_t* io, uint32_t* last, uint32_t* total) {
    if (!last && !s->need && !s->full && !s->aliases) return dir_find_fast(dir, s, io);
    uint32_t lc = dir;
    if (!dir_walk(dir, io, search_cb, s, &lc)) return 0;
    if (!last) return 1;
    uint32_t per = dir_per_cluster();
    // Count the slots to the real end of the chain (the walk may stop early)
    uint32_t base = s->ended ? s->end_slot / per * per : 0;
    uint32_t n = 1, c = lc, guard = 0;
    if (!s->ended) {
        // walked it all: count its clusters from the start
        n = 0;
        c = dir;
        for (uint32_t x = dir; clus_ok(x) && guard++ < fat32_clusters; x = fat_get_w(x, io->scratch)) {
            c = x;
            n++;
        }
    } else {
        for (uint32_t x = fat_get_w(c, io->scratch); clus_ok(x) && guard++ < fat32_clusters;
             x = fat_get_w(x, io->scratch)) {
            c = x;
            n++;
        }
    }
    *last = c;
    *total = base + n * per;
    if (s->need && !s->run_found) {
        if (s->ended) {
            s->run_start = s->cur_start;
            s->run_len = s->cur_len + (*total - s->end_slot);
        } else if (s->cur_len) {
            s->run_start = s->cur_start;
            s->run_len = s->cur_len;
        } else {
            s->run_start = *total;
            s->run_len = 0;
        }
    }
    return 1;
}

// A path, resolved down to its last part
typedef struct {
    char buf[FS_PATH_MAX];     // room for tidying the path when it needs it
    const char* path;          // the path made absolute and tidy
    uint8_t is_root;
    uint32_t dir;              // the directory that holds the last part
    fat_name_t nm;             // the last part
    dsearch_t s;               // the last part's search
} fnode_t;

// Stage 58 (Veil Hop): path_resolve for a path inside the open home. Each
// part past "/HOME/<name>/" is looked up by its stored (encrypted) name in
// its folder; a part not found that way is looked up as it is (a name
// stored before stage 58, or a stored name typed as listed when it does
// not open with this key). A new entry gets the stored name. 0 when path
// is not inside the open home (path_resolve goes on as usual), else 1 with
// the result in *rc.
// Stage 58: path_resolve_crypt's own copies of the search's small helpers,
// so the hot path keeps the code it had (kernel/layout.order)
PX_COLD static uint32_t cold_fat_get(uint32_t c, uint8_t* scratch) {
    uint64_t lba = fat32_fat_lba + (c * 4) / 512;
    const uint8_t* s = bcache_sector(lba);
    if (!s) {
        if (!ahci_read(lba, 1, (uint16_t*)scratch)) return FAT_EOC;
        s = scratch;
    }
    return ((const uint32_t*)s)[(c * 4 % 512) / 4] & 0x0FFFFFFF;
}

PX_COLD static int crypt_dir_search(uint32_t dir, dsearch_t* s, dio_t* io, uint32_t* last, uint32_t* total) {
    if (!last && !s->need && !s->full && !s->aliases) return dir_find_fast(dir, s, io);
    uint32_t lc = dir;
    if (!dir_walk(dir, io, search_cb, s, &lc)) return 0;
    if (!last) return 1;
    uint32_t per = dir_per_cluster();
    // Count the slots to the real end of the chain (the walk may stop early)
    uint32_t base = s->ended ? s->end_slot / per * per : 0;
    uint32_t n = 1, c = lc, guard = 0;
    if (!s->ended) {
        // walked it all: count its clusters from the start
        n = 0;
        c = dir;
        for (uint32_t x = dir; clus_ok(x) && guard++ < fat32_clusters; x = cold_fat_get(x, io->scratch)) {
            c = x;
            n++;
        }
    } else {
        for (uint32_t x = cold_fat_get(c, io->scratch); clus_ok(x) && guard++ < fat32_clusters;
             x = cold_fat_get(x, io->scratch)) {
            c = x;
            n++;
        }
    }
    *last = c;
    *total = base + n * per;
    if (s->need && !s->run_found) {
        if (s->ended) {
            s->run_start = s->cur_start;
            s->run_len = s->cur_len + (*total - s->end_slot);
        } else if (s->cur_len) {
            s->run_start = s->cur_start;
            s->run_len = s->cur_len;
        } else {
            s->run_start = *total;
            s->run_len = 0;
        }
    }
    return 1;
}

PX_COLD static int crypt_search(uint32_t dir, dsearch_t* s, const fat_name_t* nm, uint32_t need, int full,
                                int aliases, dio_t* io, uint32_t* last, uint32_t* total) {
    s->nm = nm;
    s->need = need;
    s->full = (uint8_t)full;
    s->aliases = (uint8_t)aliases;
    s->found = s->run_found = s->ended = 0;
    s->m.active = 0;
    s->cur_len = 0;
    s->cur_start = 0;
    s->lfn_start = 0;
    if (aliases) memset(s->used, 0, sizeof s->used);
    return crypt_dir_search(dir, s, io, last, total);
}

// fs_path_tidy, copied for path_resolve_crypt (a call from cold code would
// change how the hot path_resolve gets it inlined)
PX_COLD static int crypt_path_tidy(const char* p) {
    if (p[0] != '/') return 0;
    if (!p[1]) return 1;
    int i = 1;
    for (;;) {
        if (p[i] == '/' || !p[i]) return 0;
        if (p[i] == '.' && (p[i + 1] == '/' || !p[i + 1] ||
                            (p[i + 1] == '.' && (p[i + 2] == '/' || !p[i + 2])))) return 0;
        while (p[i] && p[i] != '/') {
            if (p[i] == '\\') return 0;
            i++;
        }
        if (i >= FS_PATH_MAX) return 0;
        if (!p[i]) return 1;
        i++;
    }
}

PX_LATE3 static int path_resolve_crypt3(const char* path, fnode_t* f, dio_t* io, uint32_t need, int full,
                                       int aliases, uint32_t* last, uint32_t* total, int* rc);
// stage 65: the body is path_resolve_crypt3 (.pxl_text3); this stub keeps the old size here
PX_COLD static int path_resolve_crypt(const char* path, fnode_t* f, dio_t* io, uint32_t need, int full,
                                      int aliases, uint32_t* last, uint32_t* total, int* rc) {
    PX_FILL(1137);
    return path_resolve_crypt3(path, f, io, need, full, aliases, last, total, rc);
}

// FSE_OK with f->s.found saying whether the last part is there; NOENT or
// NOTDIR when a directory on the way is missing or is a file; NAME; IO.
static int path_resolve(const char* path, fnode_t* f, dio_t* io, uint32_t need, int full,
                        int aliases, uint32_t* last, uint32_t* total) {
    int rc;
    if (__builtin_expect(fcrypt_names, 0) && path_resolve_crypt(path, f, io, need, full, aliases, last, total, &rc))
        return rc;
    // Paths from system calls are already tidy (joined with the working
    // directory), so most of the time this is only a scan
    if (fs_path_tidy(path)) {
        f->path = path;
    } else {
        if (fs_path_join(NULL, path, f->buf, FS_PATH_MAX) < 0) return FSE_NAME;
        f->path = f->buf;
    }
    f->dir = fat32_root_cluster;
    f->is_root = f->path[1] == 0;
    if (f->is_root) return FSE_OK;
    const char* p = f->path + 1;
    for (;;) {
        const char* e = p;
        while (*e && *e != '/') e++;
        int leaf = !*e;
        if (!fat_name_parse(p, (int)(e - p), &f->nm)) return leaf ? FSE_NAME : FSE_NOENT;
        if (leaf) {
            if (need == NEED_AUTO) need = (uint32_t)fat_lfn_count(&f->nm) + 1;
            // An 8.3 name is its own short name: no alias numbers to collect
            dsearch_init(&f->s, &f->nm, need, full, aliases && !f->nm.fits83);
            return dir_search(f->dir, &f->s, io, last, total) ? FSE_OK : FSE_IO;
        }
        dsearch_init(&f->s, &f->nm, 0, 0, 0);
        if (!dir_search(f->dir, &f->s, io, NULL, NULL)) return FSE_IO;
        if (!f->s.found) return FSE_NOENT;
        if (!(f->s.ent.attr & 0x10)) return FSE_NOTDIR;
        f->dir = dir_cluster_of(&f->s.ent);
        p = e + 1;
    }
}

int fat32_lookup(const char* path, fat32_info_t* out, int want_gen) {
    if (!fat32_ready) return FSE_IO;
    fnode_t f;
    dio_t io;
    io.scratch = NULL;
    io.tp = NULL;
    io.npend = 0;
    uint64_t until = 0;
    int rc;
    for (;;) {
        uint32_t seq = __atomic_load_n(&fs_seq, __ATOMIC_ACQUIRE);
        if (seq & 1) {
            if (!fs_wait_writer(&until)) { rc = FSE_BUSY; break; }
            continue;
        }
        uint32_t dgen = __atomic_load_n(&dir_gen, __ATOMIC_ACQUIRE);
        io.npend = 0;
        rc = path_resolve(path, &f, &io, 0, 0, 0, NULL, NULL);
        if (rc == FSE_OK) {
            if (f.is_root) {
                out->cluster = fat32_root_cluster;
                out->size = 0;
                out->attr = 0x10;
                out->gen = 0;
            } else if (!f.s.found) {
                rc = FSE_NOENT;
            } else {
                out->cluster = (f.s.ent.attr & 0x10) ? dir_cluster_of(&f.s.ent) : ent_cluster(&f.s.ent);
                out->size = f.s.ent.file_size;
                out->attr = f.s.ent.attr;
                if (__builtin_expect(out->attr & FCRYPT_SEALED, 0)) out->size = fcrypt_size(out->cluster, out->size);
                // only open needs it (an extra load costs stat ~1 us in QEMU)
                out->gen = (want_gen && !(out->attr & 0x10)) ? fat32_cluster_gen(out->cluster) : 0;
            }
        }
        if (__atomic_load_n(&fs_seq, __ATOMIC_ACQUIRE) == seq) {
            if (io.npend) nc_commit(&io, dgen);
            break;
        }
    }
    dio_done(&io);
    return rc;
}

// The old calls, for files only
int fat32_stat_gen(const char* path, uint32_t* out_cluster, uint32_t* out_size,
                   uint8_t* out_attr, uint8_t* out_gen) {
    fat32_info_t i;
    if (fat32_lookup(path, &i, out_gen != NULL) != FSE_OK || (i.attr & 0x18)) return 0;
    *out_cluster = i.cluster;
    *out_size = i.size;
    *out_attr = i.attr;
    if (out_gen) *out_gen = i.gen;
    return 1;
}

int fat32_stat(const char* path, uint32_t* out_cluster, uint32_t* out_size, uint8_t* out_attr) {
    return fat32_stat_gen(path, out_cluster, out_size, out_attr, NULL);
}

PX_SIDE int fat32_find_file(const char* path, uint32_t* out_cluster, uint32_t* out_size) {
    uint8_t attr;
    return fat32_stat(path, out_cluster, out_size, &attr);
}

// --- Listing ---
struct lctx {
    fat_lfn_collect_t c;
    uint32_t from, next, dir;
    fat32_list_fn fn;
    void* ctx;
    char name[FAT_NAME_UTF8_MAX];
};

// Stage 58: an entry of the open home as it is shown, its stored name
// opened and a sealed file's real size
PX_LATE3 static int list_slot_crypt3(struct lctx* l, uint32_t slot, const fat32_dirent_t* e, int n);
// stage 65: the body is list_slot_crypt3 (.pxl_text3); this stub keeps the old size here
PX_COLD static int list_slot_crypt(struct lctx* l, uint32_t slot, const fat32_dirent_t* e, int n) {
    PX_FILL(201);
    return list_slot_crypt3(l, slot, e, n);
}

static int list_slot(uint32_t slot, const fat32_dirent_t* e, void* x) {
    struct lctx* l = (struct lctx*)x;
    uint8_t c0 = e->name[0];
    l->next = slot;
    if (c0 == 0x00) return 1;
    if (c0 == 0xE5) { l->c.active = 0; return 0; }
    if (e->attr == 0x0F) { fat_lfn_collect_step(&l->c, (const uint8_t*)e); return 0; }
    if (slot < l->from || (e->attr & 0x08) || c0 == '.') { l->c.active = 0; return 0; }
    int n = fat_entry_name(&l->c, (const uint8_t*)e, l->name, sizeof l->name);
    if (__builtin_expect(fcrypt_names, 0)) return list_slot_crypt(l, slot, e, n);
    if (l->fn(l->name, n, e, slot, l->ctx)) return 1;
    l->next = slot + 1;
    return 0;
}

int fat32_list_dir(uint32_t dir, uint32_t from, fat32_list_fn fn, void* ctx, uint32_t* next) {
    if (!fat32_ready) return FSE_IO;
    struct lctx* l = (struct lctx*)kmalloc(sizeof *l);
    if (!l) return FSE_SPACE;
    dio_t io = { .scratch = NULL };
    uint64_t until = 0;
    int rc = FSE_OK;
    for (int first = 1;; first = 0) {
        uint32_t seq = __atomic_load_n(&fs_seq, __ATOMIC_ACQUIRE);
        if (seq & 1) {
            if (!fs_wait_writer(&until)) { rc = FSE_BUSY; break; }
            continue;
        }
        if (!first) fn(NULL, 0, NULL, 0, ctx);     // start again
        l->c.active = 0;
        l->from = from;
        l->next = from;
        l->fn = fn;
        l->ctx = ctx;
        l->dir = dir;
        uint32_t lastc = dir;
        rc = dir_walk(dir, &io, list_slot, l, &lastc) ? FSE_OK : FSE_IO;
        if (__atomic_load_n(&fs_seq, __ATOMIC_ACQUIRE) == seq) break;
    }
    if (next) *next = l->next;
    dio_done(&io);
    kfree(l);
    // stage 64: callers take any FSE code from here (as up to stage 63); the
    // link-time optimizer had begun to narrow it, which changed sys_readdir
    __asm__("" : "+r"(rc));
    return rc;
}

static int root_print(const char* name, int n, const fat32_dirent_t* d, uint32_t slot, void* ctx) {
    (void)n; (void)slot; (void)ctx;
    if (!name) return 0;
    write_serial("  ");
    write_serial(name);
    if (d->attr & 0x10) write_serial(" <DIR>");
    else { write_serial(" size="); write_serial_hex(d->file_size); }
    write_serial("\n");
    return 0;
}

PX_SIDE void fat32_list_root() {
    if (!fat32_ready) return;
    write_serial("[FS] Root directory:\n");
    fat32_list_dir(fat32_root_cluster, 0, root_print, NULL, NULL);
}

struct each_ctx { void (*cb)(const fat32_dirent_t* entry, void* ctx); void* ctx; };

static int each_cb(const char* name, int n, const fat32_dirent_t* d, uint32_t slot, void* c) {
    (void)n; (void)slot;
    struct each_ctx* e = (struct each_ctx*)c;
    if (name) e->cb(d, e->ctx);
    return 0;
}

int fat32_for_each_root_entry(void (*cb)(const fat32_dirent_t* entry, void* ctx), void* ctx) {
    if (!fat32_ready) return 0;
    struct each_ctx e = { cb, ctx };
    return fat32_list_dir(fat32_root_cluster, 0, each_cb, &e, NULL) == FSE_OK;
}

// --- Changing directories ---

// The sector that holds slot k of directory dir
static uint8_t* slot_sector(uint32_t dir, uint32_t k, uint64_t* lba, uint8_t* scratch) {
    uint32_t per = dir_per_cluster(), c = dir;
    for (uint32_t i = 0; i < k / per; i++) {
        c = fat_get_w(c, scratch);
        if (!clus_ok(c)) return NULL;
    }
    *lba = cluster_to_lba(c) + (k % per) / 16;
    return sec_ref(*lba, scratch);
}

// count entries at slots start.. of dir (ents NULL: mark them deleted).
// Each sector is held (Order Hop) at level lvl, the sector at one_lba at
// one_lvl. Between sectors of one call the order is free: a long name's
// parts without their 8.3 entry are only orphans (and, deleted first, a
// short-named file).
static int slots_put(uint32_t dir, uint32_t start, uint32_t count, const uint8_t (*ents)[32],
                     uint8_t* scratch, int lvl, uint64_t one_lba, int one_lvl) {
    uint32_t k = 0;
    while (k < count) {
        uint64_t lba;
        uint8_t* sec = slot_sector(dir, start + k, &lba, scratch);
        if (!sec) return 0;
        int h = hold(lba, sec, lba == one_lba ? one_lvl : lvl, scratch);
        if (!h) return 0;
        for (uint32_t i = (start + k) % 16; i < 16 && k < count; i++, k++) {
            if (ents) memcpy(sec + i * 32, ents[k], 32);
            else sec[i * 32] = 0xE5;
        }
        if (h == 2 && !hold_sync(lba, sec)) return 0;
    }
    return 1;
}

// A sector of a new cluster out without waiting when it lives in the sector
// cache (its memory stays as it is), else now
static int sec_out(uint64_t lba, const uint8_t* d, const uint8_t* scratch) {
    if (d == scratch) return ahci_write(lba, 1, (const uint16_t*)d);
    uint64_t ph = (uint64_t)d - HHDM_OFFSET;
    uint32_t b = 512;
    return ahci_write_async(lba, 1, &ph, &b, 1);
}

static void dot_entry(fat32_dirent_t* d, const char* name, uint32_t cluster, const fat32_dirent_t* t);

// Zero the sectors of a new directory cluster on the disk, without waiting
// (level 0: nothing points at it yet). With base, the first sector gets the
// "." and ".." entries of a new folder whose parent is parent.
static int zero_cluster(uint32_t c, uint8_t* scratch, const fat32_dirent_t* base, uint32_t parent) {
    uint64_t lba = cluster_to_lba(c);
    for (uint32_t s = 0; s < fat32_spc; s++) {
        uint8_t* d = sec_ref(lba + s, scratch);
        if (!d) return 0;
        memset(d, 0, 512);
        if (base && !s) {
            dot_entry((fat32_dirent_t*)d, ".", c, base);
            dot_entry((fat32_dirent_t*)d + 1, "..", parent, base);
        }
        if (!sec_out(lba + s, d, scratch)) return 0;
    }
    return 1;
}

// n more zeroed clusters after last
static int dir_extend(uint32_t last, uint32_t n, uint8_t* scratch) {
    uint32_t c = alloc_chain(n, scratch);
    if (!c) return 0;
    for (uint32_t x = c, i = 0; i < n; i++) {
        if (!zero_cluster(x, scratch, NULL, 0)) return 0;
        x = fat_get_w(x, scratch);
    }
    // Order Hop: the zeroed clusters and their FAT entries are safe on the
    // disk before the folder's chain points at them
    if (!fat_flush(scratch, 1) || !wdrain() || !ahci_flush()) return 0;
    return fat_set(last, c, scratch);
}

static void stamp(fat32_dirent_t* d, int created) {
    rtc_time_t now;
    rtc_read(&now);
    d->wrt_date = d->lst_acc_date = rtc_fat_date(&now);
    d->wrt_time = rtc_fat_time(&now);
    if (created || !d->crt_date) { d->crt_date = d->wrt_date; d->crt_time = d->wrt_time; }
}

static void set_cluster(fat32_dirent_t* d, uint32_t c) {
    d->fst_clus_hi = (uint16_t)(c >> 16);
    d->fst_clus_lo = (uint16_t)c;
}

typedef struct {
    fnode_t a, b;
    uint8_t ents[21][32];
} fwork_t;

// The 8.3 name for a new entry: the name itself when it is one, else the
// first free alias NAME~N
static int pick_short(const fnode_t* f, uint8_t out[11]) {
    if (f->nm.fits83) {
        memcpy(out, f->nm.short11, 11);
        if (out[0] == 0xE5) out[0] = 0x05;
        return 1;
    }
    for (uint32_t n = 1; n < 1024; n++)
        if (!(f->s.used[n >> 3] & (1u << (n & 7)))) { fat_alias_make(&f->nm, n, out); return 1; }
    return 0;
}

// Put a new entry for f's last part (base: its 8.3 entry, name aside) in
// f's directory, in the free run the search found, growing the directory
// when the run is short. FAT changes go out first. FSE_*.
static int add_entry(fwork_t* w, fnode_t* f, const fat32_dirent_t* base, uint32_t last,
                     uint32_t total, uint8_t* page, uint8_t* scratch, int lvl, uint64_t one_lba) {
    (void)total;
    uint8_t sh[11];
    if (!pick_short(f, sh)) return FSE_EXISTS;
    int L = fat_lfn_count(&f->nm);
    uint8_t sum = fat_lfn_sum(sh);
    for (int i = 0; i < L; i++) fat_lfn_entry(w->ents[i], &f->nm, L - i, sum);
    memcpy(w->ents[L], base, 32);
    memcpy(w->ents[L], sh, 11);
    w->ents[L][12] = f->nm.needs_lfn ? 0 : f->nm.ntcase;
    uint32_t n = (uint32_t)L + 1;
    uint32_t start = f->s.run_start, have = f->s.run_len, pad = 0;
    if (n <= 16 && start / 16 != (start + n - 1) / 16) {
        // the run at the directory's end crosses a sector: start at the next
        // one, the free slots before it turned into deleted ones (else the
        // end marker would hide the new entry)
        uint32_t b = (start | 15) + 1;
        have = have > b - start ? have - (b - start) : 0;
        pad = b - start;
        start = b;
    }
    if (start + n > DIR_MAX_SLOTS) return FSE_SPACE;
    if (have < n) {
        uint32_t per = dir_per_cluster();
        if (!dir_extend(last, (n - have + per - 1) / per, scratch)) return FSE_SPACE;
    }
    if (!fat_flush(page, 7)) return FSE_IO;
    if (__builtin_expect(gone_n, 0) && !gone_check(&f->nm, sh, f->dir)) return FSE_IO;
    const uint8_t (*e)[32] = (const uint8_t (*)[32])w->ents;
    if (__builtin_expect(pad, 0) && !slots_put(f->dir, start - pad, pad, NULL, scratch, 0, 0, 1)) return FSE_IO;
    if (__builtin_expect(n > 16, 0)) {
        // too long for one sector: the long name first, on the disk, then
        // its 8.3 entry (lost on the way, the parts are only orphans)
        if (!slots_put(f->dir, start, n - 1, e, scratch, lvl, one_lba, 1) || !commit_run()) return FSE_IO;
        return slots_put(f->dir, start + n - 1, 1, e + n - 1, scratch, lvl, one_lba, 1) ? FSE_OK : FSE_IO;
    }
    return slots_put(f->dir, start, n, e, scratch, lvl, one_lba, 1) ? FSE_OK : FSE_IO;
}

// Shared start of the writing calls: a page (7 sectors, then scratch), the
// work area and the writer lock
// own: a kmalloc'd buffer the call sent data from, freed once its writes
// end. waits: 1 when data went out from the caller's own memory (the call
// then waits, because that memory may change once it returns).
typedef struct {
    void* pg; uint8_t* page; uint8_t* scratch; fwork_t* w; int how;
    void* own; uint32_t own_len; int waits;
} wctx_t;

static int wbegin(wctx_t* c) {
    if (!fat32_ready) return FSE_IO;
    c->pg = pmm_alloc_page();
    c->w = (fwork_t*)kmalloc(sizeof(fwork_t));
    if (!c->pg || !c->w) {
        if (c->pg) pmm_free_page(c->pg);
        if (c->w) kfree(c->w);
        return FSE_SPACE;
    }
    c->page = (uint8_t*)((uint64_t)c->pg + HHDM_OFFSET);
    c->scratch = c->page + 7 * 512;
    c->own = NULL;
    c->own_len = 0;
    c->waits = 0;
    c->how = begin_write();
    if (!c->how) { pmm_free_page(c->pg); kfree(c->w); return FSE_BUSY; }
    return FSE_OK;
}

// Close Hop: the writes still run; their memory waits for a drain (the
// commit within COMMIT_QUIET_MS of quiet, or a full list). Nothing is freed
// or polled here: a call that comes right after saves (an unlink, say) does
// not pay for their memory. 0 when the list is full.
PX_SIDE static int wgift(wctx_t* c) {
    if (wpend_n >= WPEND_MAX || wpend_bytes + c->own_len > WPEND_BYTES) return 0;
    wpend_pg[wpend_n] = c->pg;
    wpend_buf[wpend_n] = c->own;
    wpend_n++;
    wpend_bytes += c->own_len;
    commit_mark();
    fat32_closes_quick++;
    return 1;
}

static int wend(wctx_t* c, int rc) {
    if (!fat_flush(c->page, 8) && rc == FSE_OK) rc = FSE_IO;
    // Nothing in flight and nothing waiting (an unlink or rename after a
    // commit): no call out of line at all. Otherwise the page joins the
    // pending list, and the next commit frees it
    int idle = !wpend_n && ahci_write_idle();
    if (idle || rc != FSE_OK || c->waits || !wgift(c)) {
        // Everything sent without waiting has ended before the lock goes
        // and before the caller's memory may change
        if (!idle && !wdrain() && rc == FSE_OK) rc = FSE_IO;
        pmm_free_page(c->pg);
        if (c->own) kfree(c->own);
    }
    if (__builtin_expect(fat32_commit_due, 0)) commit_late();
    end_write(c->how);
    kfree(c->w);
    return rc;
}

// Close Hop's parts of a save sit beside the cold code, so the save keeps
// the size and place it had (kernel/layout.order)
PX_SIDE static int give_back(void* given, int rc) {
    if (given) kfree(given);
    return rc;
}

// The data's memory: handed over (freed when its writes end), or the
// caller's (the call waits for its writes)
PX_SIDE static void own_set(wctx_t* c, void* given, uint32_t len) {
    c->own = given;
    c->own_len = given ? len : 0;
    c->waits = !given && len;
}

// Appending writes the old contents and the new bytes to new clusters, from
// memory the save owns (freed when its writes end). NULL with *rc set if not.
PX_SIDE static uint8_t* join_old(wctx_t* c, uint32_t old_cluster, uint32_t old_size,
                                 const uint8_t* data, uint32_t len, void* given, int* rc) {
    if ((uint64_t)old_size + len > FAT32_WRITE_MAX) { *rc = FSE_SPACE; return NULL; }
    uint8_t* joined = (uint8_t*)kmalloc(old_size + len);
    if (!joined) { *rc = FSE_SPACE; return NULL; }
    // an encrypted old part is decrypted (stage 54) and checked (stage 58)
    if (fcrypt_read_file(old_cluster, old_size, joined) != old_size) { kfree(joined); return NULL; }
    memcpy(joined + old_size, data, len);
    if (given) kfree(given);
    c->own = joined;
    c->own_len = old_size + len;
    c->waits = 0;
    return joined;
}

PX_COLD static int crypt_write_file(const char* path, const uint8_t* data, uint32_t len, uint32_t flags);

// (its own copy, kept where it was: fat32_save is the way in, stage 54)
__attribute__((noinline)) int fat32_write_file(const char* path, const uint8_t* data, uint32_t len, uint32_t flags) {
    void* given = (flags & FSW_GIFT) ? (void*)data : NULL;
    if (len > FAT32_WRITE_MAX) return give_back(given, FSE_SPACE);
    wctx_t c;
    int rc = wbegin(&c);
    if (rc != FSE_OK) return give_back(given, rc);
    own_set(&c, given, len);
    fnode_t* f = &c.w->a;
    dio_t io = { .scratch = c.scratch };
    uint32_t last = 0, total = 0;
    rc = path_resolve(path, f, &io, NEED_AUTO, 0, 1, &last, &total);
    if (rc != FSE_OK) goto out;
    if (f->is_root) { rc = FSE_ISDIR; goto out; }
    rc = FSE_IO;

    uint32_t old_cluster = 0, old_size = 0;
    uint8_t attr = (flags & FSW_ATTR_SET) ? (uint8_t)(flags >> 24) : FAT_ATTR_ARCHIVE;
    if (f->s.found) {
        fat32_dirent_t* d = &f->s.ent;
        if (d->attr & 0x10) { rc = FSE_ISDIR; goto out; }
        if (entry_locked(d, flags)) { rc = FSE_PERM; goto out; }
        if (flags & FSW_EXCL) { rc = FSE_EXISTS; goto out; }
        old_cluster = ent_cluster(d);
        old_size = d->file_size;
        if (!(flags & FSW_ATTR_SET)) attr = d->attr | FAT_ATTR_ARCHIVE;
    }

    if ((flags & FSW_APPEND) && old_size) {
        const uint8_t* joined = join_old(&c, old_cluster, old_size, data, len, given, &rc);
        if (!joined) goto out;
        data = joined;
        len += old_size;
    }

    uint32_t first = 0;
    if (len) {
        uint32_t n = (len + fat32_cluster_bytes - 1) / fat32_cluster_bytes;
        first = alloc_chain(n, c.scratch);
        if (!first) { rc = FSE_SPACE; goto out; }
        if (!write_chain(first, data, len, c.page)) goto out;
    }

    if (f->s.found) {
        // The new chain's FAT entries go out before the entry that points at it
        if (!fat_flush(c.page, 7)) goto out;
        uint64_t lba;
        uint8_t* sec = slot_sector(f->dir, f->s.slot, &lba, c.scratch);
        if (!sec) goto out;
        int h = hold(lba, sec, 1, c.scratch);
        if (!h) goto out;
        fat32_dirent_t* d = &((fat32_dirent_t*)sec)[f->s.slot % 16];
        d->attr = attr;
        set_cluster(d, first);
        d->file_size = len;
        stamp(d, 0);
        if (h == 2 && !hold_sync(lba, sec)) goto out;
    } else {
        fat32_dirent_t base;
        memset(&base, 0, sizeof base);
        base.attr = attr;
        set_cluster(&base, first);
        base.file_size = len;
        stamp(&base, 1);
        rc = add_entry(c.w, f, &base, last, total, c.page, c.scratch, 1, 0);
        if (rc != FSE_OK) {
            if (first) free_chain(first, c.scratch);
            goto out;
        }
    }

    if (old_cluster) free_later(old_cluster);
    // Keep the new contents in the file cache: reading back what was just
    // saved then needs no disk (as with any system's page cache)
    if (first) fcache_put_written(first, len, fat32_cluster_gen(first), data);
    __atomic_add_fetch(&fat32_files_written, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&fat32_bytes_written, len, __ATOMIC_RELAXED);
    rc = FSE_OK;
out:
    return wend(&c, rc);
}

// Close Hop moved parts of these out (beside the cold code): fillers keep
// the code after each where stage 39 had it (kernel/layout.order)
PX_PAD(fat32_write_file_pad, 0)    // 16 before stage 53 (attributes now set by a caller)
PX_PAD(wbegin_pad, 0)       // 64 before stage 58 (Veil Hop: lookups and listings grew)
PX_PAD(wend_pad, 0)         // 112 before stage 58
PX_PAD(add_entry_pad, 176)  // 224 before stage 58
PX_PAD(free_chain_pad, 208)

// Stage 58: the last 64 bytes of a sealed file (fcrypt.h): its last cluster
PX_COLD int fat32_read_tail(uint32_t first, uint32_t disk, uint8_t out[64]) {
    uint32_t cb = fat32_cluster_bytes;
    if (!fat32_ready || first < 2 || !cb || cb > 4096 || disk < cb || disk % cb) return 0;
    void* tp = pmm_alloc_page();
    if (!tp) return 0;
    uint32_t c = first;
    for (uint32_t i = 1; i < disk / cb && c >= 2 && c < 0x0FFFFFF8; i++)
        c = cold_fat_get(c, (uint8_t*)((uint64_t)tp + HHDM_OFFSET));
    if (c < 2 || c >= 0x0FFFFFF8) { pmm_free_page(tp); return 0; }
    uint8_t* tmp = (uint8_t*)((uint64_t)tp + HHDM_OFFSET);
    int ok = fat32_read_cluster(c, tmp);
    if (ok) memcpy(out, tmp + cb - 64, 64);
    pmm_free_page(tp);
    return ok;
}

// --- Stage 54 (Vault Hop): saves while some user has a home key -------------
// The same steps as fat32_write_file (keep the two alike), out of .text,
// with three more: a save inside the logged-in user's home goes to the disk
// encrypted (a fresh random value in its directory entry, fcrypt.h), the
// file cache gets the plain contents, and a save into another keyed home
// is refused (its user is not logged in, so it could only be stored plain).
#define CRYPT_PIECE (256u * 1024)        // stage 57: bytes encrypted before their write goes out
#define CRYPT_INPLACE_MIN (256u * 1024)  // stage 58: smaller saves are padded in a new buffer
PX_LATE3 static int crypt_write_late3(const char* path, const uint8_t* data, uint32_t len, uint32_t flags);
// stage 64: the body is crypt_write_late3 (.pxl_text3); this stub keeps the old size here
PX_LATE static int crypt_write_late(const char* path, const uint8_t* data, uint32_t len, uint32_t flags) {
    PX_FILL(2952);
    return crypt_write_late3(path, data, len, flags);
}
// stage 61: the body is crypt_write_late (.pxl_text); this stub keeps the old size here
PX_COLD static int crypt_write_file(const char* path, const uint8_t* data, uint32_t len, uint32_t flags) {
    PX_FILL(2814);
    return crypt_write_late(path, data, len, flags);
}

// Stage 54: a save of 4 KB or more starts on a 4 KB boundary of the disk,
// so its pages go out as whole pages (one piece each, and no half-written
// 4 KB sector on a disk with 4 KB physical sectors). The allocator takes the
// first free clusters from its hint on; this moves the hint up to the next
// boundary (never back: another save may have moved it meanwhile). The few
// clusters skipped stay free for later files.
PX_SIDE static void align_hint(void) {
    uint32_t spc = fat32_spc;
    if (!spc || spc >= 8 || 8 % spc || fat32_data_lba % spc) return;
    uint32_t h = __atomic_load_n(&alloc_hint, __ATOMIC_RELAXED);
    if (h < 3) return;
    uint32_t c = h;
    while ((fat32_data_lba + (uint64_t)(c - 2) * spc) % 8) c++;
    if (c != h && c < fat32_clusters)
        __atomic_compare_exchange_n(&alloc_hint, &h, c, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}

// The way in for every save (stage 54): with no keyed user it goes straight
// on to fat32_write_file, whose code stays the same as before
PX_SIDE int fat32_save(const char* path, const uint8_t* data, uint32_t len, uint32_t flags) {
    if (len >= 4096) align_hint();
    if (__builtin_expect(fcrypt_on, 0)) return crypt_write_file(path, data, len, flags);
    return fat32_write_file(path, data, len, flags);
}

// Remove f's entries (its long name too) from its directory
static int drop_entry(const fnode_t* f, uint8_t* scratch, int lvl, uint64_t one_lba) {
    uint32_t a = f->s.first_slot, b = f->s.slot;
    gone_note(&f->nm, f->s.ent.name, f->dir);
    if (__builtin_expect(a / 16 != b / 16, 0)) {
        // over two sectors (a very long name, or made elsewhere): the 8.3
        // entry goes first, on the disk, then the long name's parts
        if (!slots_put(f->dir, b, 1, NULL, scratch, lvl, one_lba, 1) || !commit_run()) return 0;
        return slots_put(f->dir, a, b - a, NULL, scratch, 1, 0, 1);
    }
    return slots_put(f->dir, a, b - a + 1, NULL, scratch, lvl, one_lba, 1);
}

int fat32_delete(const char* path, uint32_t flags) {
    wctx_t c;
    int rc = wbegin(&c);
    if (rc != FSE_OK) return rc;
    fnode_t* f = &c.w->a;
    dio_t io = { .scratch = c.scratch };
    rc = path_resolve(path, f, &io, 0, 0, 0, NULL, NULL);
    if (rc != FSE_OK) goto out;
    if (f->is_root || (f->s.found && (f->s.ent.attr & 0x10))) { rc = FSE_ISDIR; goto out; }
    if (!f->s.found) { rc = FSE_NOENT; goto out; }
    if (entry_locked(&f->s.ent, flags)) { rc = FSE_PERM; goto out; }
    rc = FSE_IO;
    if (!drop_entry(f, c.scratch, 1, 0)) goto out;
    uint32_t cl = ent_cluster(&f->s.ent);
    if (cl) free_later(cl);
    rc = FSE_OK;
out:
    return wend(&c, rc);
}

int fat32_set_attr(const char* path, uint8_t set, uint8_t clear) {
    wctx_t c;
    int rc = wbegin(&c);
    if (rc != FSE_OK) return rc;
    fnode_t* f = &c.w->a;
    dio_t io = { .scratch = c.scratch };
    rc = path_resolve(path, f, &io, 0, 0, 0, NULL, NULL);
    if (rc != FSE_OK) goto out;
    if (f->is_root) { rc = FSE_PERM; goto out; }
    if (!f->s.found) { rc = FSE_NOENT; goto out; }
    rc = FSE_IO;
    uint64_t lba;
    uint8_t* sec = slot_sector(f->dir, f->s.slot, &lba, c.scratch);
    if (!sec) goto out;
    int h = hold(lba, sec, 1, c.scratch);
    if (!h) goto out;
    fat32_dirent_t* d = &((fat32_dirent_t*)sec)[f->s.slot % 16];
    uint8_t keep = FAT_ATTR_RO | FAT_ATTR_HIDDEN | FAT_ATTR_SYS | FAT_ATTR_ARCHIVE;
    d->attr = (uint8_t)((d->attr & ~(clear & keep)) | (set & keep));
    if (h == 1 || hold_sync(lba, sec)) rc = FSE_OK;
out:
    return wend(&c, rc);
}

static void dot_entry(fat32_dirent_t* d, const char* name, uint32_t cluster, const fat32_dirent_t* t) {
    memset(d, 0, sizeof *d);
    memset(d->name, ' ', 11);
    for (int i = 0; name[i]; i++) d->name[i] = (uint8_t)name[i];
    d->attr = 0x10;
    set_cluster(d, cluster);
    d->crt_date = t->crt_date; d->crt_time = t->crt_time;
    d->wrt_date = t->wrt_date; d->wrt_time = t->wrt_time;
    d->lst_acc_date = t->lst_acc_date;
}

int fat32_mkdir(const char* path, uint32_t flags) {
    (void)flags;
    wctx_t c;
    int rc = wbegin(&c);
    if (rc != FSE_OK) return rc;
    fnode_t* f = &c.w->a;
    dio_t io = { .scratch = c.scratch };
    uint32_t last = 0, total = 0;
    rc = path_resolve(path, f, &io, NEED_AUTO, 0, 1, &last, &total);
    if (rc != FSE_OK) goto out;
    if (f->is_root || f->s.found) { rc = FSE_EXISTS; goto out; }
    uint32_t nc = alloc_chain(1, c.scratch);
    if (!nc) { rc = FSE_SPACE; goto out; }
    rc = FSE_IO;
    fat32_dirent_t base;
    memset(&base, 0, sizeof base);
    base.attr = 0x10;
    set_cluster(&base, nc);
    stamp(&base, 1);
    // The new folder's cluster goes out without waiting (level 0); its entry
    // in the parent is held (Order Hop)
    if (!zero_cluster(nc, c.scratch, &base, f->dir == fat32_root_cluster ? 0 : f->dir)) {
        free_chain(nc, c.scratch);
        goto out;
    }
    rc = add_entry(c.w, f, &base, last, total, c.page, c.scratch, 1, 0);
    if (rc != FSE_OK) free_chain(nc, c.scratch);
    else if (__builtin_expect(fcrypt_names, 0)) fcrypt_map_put(f->dir, &f->nm, &base, f->path);   // stage 59
out:
    return wend(&c, rc);
}

static int nonempty_cb(uint32_t slot, const fat32_dirent_t* e, void* ctx) {
    (void)slot;
    uint8_t c0 = e->name[0];
    if (c0 == 0x00) return 1;
    if (c0 == 0xE5 || e->attr == 0x0F || (e->attr & 0x08)) return 0;
    if (c0 == '.' && (e->name[1] == ' ' || (e->name[1] == '.' && e->name[2] == ' '))) return 0;
    *(int*)ctx = 1;
    return 1;
}

static int dir_empty(uint32_t dir, uint8_t* scratch, int* empty) {
    int any = 0;
    dio_t io = { .scratch = scratch };
    if (!dir_walk(dir, &io, nonempty_cb, &any, NULL)) return 0;
    *empty = !any;
    return 1;
}

int fat32_rmdir(const char* path, uint32_t flags) {
    wctx_t c;
    int rc = wbegin(&c);
    if (rc != FSE_OK) return rc;
    dir_gen_bump();                   // a folder may go: the name cache forgets all
    fnode_t* f = &c.w->a;
    dio_t io = { .scratch = c.scratch };
    rc = path_resolve(path, f, &io, 0, 0, 0, NULL, NULL);
    if (rc != FSE_OK) goto out;
    if (f->is_root) { rc = FSE_BUSY; goto out; }
    if (!f->s.found) { rc = FSE_NOENT; goto out; }
    if (!(f->s.ent.attr & 0x10)) { rc = FSE_NOTDIR; goto out; }
    if (entry_locked(&f->s.ent, flags)) { rc = FSE_PERM; goto out; }
    rc = FSE_IO;
    uint32_t dc = ent_cluster(&f->s.ent);
    int empty = 0;
    if (dc && !dir_empty(dc, c.scratch, &empty)) goto out;
    if (dc && !empty) { rc = FSE_NOTEMPTY; goto out; }
    if (!drop_entry(f, c.scratch, 1, 0)) goto out;
    if (dc) free_later(dc);
    rc = FSE_OK;
out:
    return wend(&c, rc);
}

// Move or rename. An existing target is replaced (an empty directory by a
// directory, a file by a file) by pointing its own entry at the moved
// contents, so the target name never goes missing. The new entry goes on
// the disk before the old one is taken away.
// Order Hop made renames longer; they are rare, so the code sits beside the
// cold code and a filler keeps its old place (the path code after it stays put)
PX_PAD(fat32_rename_pad, 1296)   // stage 59: 1344 before fat32_mkdir told the home map of new folders
PX_SIDE int fat32_rename(const char* from, const char* to, uint32_t flags) {
    wctx_t c;
    int rc = wbegin(&c);
    if (rc != FSE_OK) return rc;
    fnode_t* a = &c.w->a;
    fnode_t* b = &c.w->b;
    dio_t io = { .scratch = c.scratch };
    uint32_t last = 0, total = 0;
    rc = path_resolve(from, a, &io, 0, 0, 0, NULL, NULL);
    if (rc != FSE_OK) goto out;
    if (a->is_root) { rc = FSE_BUSY; goto out; }
    if (!a->s.found) { rc = FSE_NOENT; goto out; }
    if (entry_locked(&a->s.ent, flags)) { rc = FSE_PERM; goto out; }
    rc = path_resolve(to, b, &io, NEED_AUTO, 1, 1, &last, &total);
    if (rc != FSE_OK) goto out;
    if (b->is_root) { rc = FSE_BUSY; goto out; }
    int a_dir = (a->s.ent.attr & 0x10) != 0;
    if (a_dir || (b->s.found && (b->s.ent.attr & 0x10))) dir_gen_bump();   // a folder moves
    int n = 0;
    while (a->path[n] && a->path[n] == b->path[n]) n++;
    if (!a->path[n] && !b->path[n]) { rc = FSE_OK; goto out; }   // the very same path
    if (a_dir && !a->path[n] && b->path[n] == '/') { rc = FSE_NAME; goto out; }   // not into itself
    int same = b->s.found && b->dir == a->dir && b->s.slot == a->s.slot;   // only the case changes
    uint32_t replaced = 0;
    rc = FSE_IO;
    if (b->s.found && !same) {
        int b_dir = (b->s.ent.attr & 0x10) != 0;
        if (b_dir && !a_dir) { rc = FSE_ISDIR; goto out; }
        if (!b_dir && a_dir) { rc = FSE_NOTDIR; goto out; }
        if (entry_locked(&b->s.ent, flags)) { rc = FSE_PERM; goto out; }
        replaced = ent_cluster(&b->s.ent);
        if (b_dir && replaced) {
            int empty = 0;
            if (!dir_empty(replaced, c.scratch, &empty)) goto out;
            if (!empty) { rc = FSE_NOTEMPTY; goto out; }
        }
    }
    // Order Hop: the old entry leaves the disk first (level 1), a moved
    // folder's ".." changes next (2), the new entry comes last (3); a cut in
    // between leaves the old name, or nothing (lost clusters), never both.
    // An entry in the old one's very sector goes with it in one write.
    if (hold_n && !commit_run()) goto out;
    uint64_t a8;
    if (!slot_sector(a->dir, a->s.slot, &a8, c.scratch)) goto out;
    uint32_t na = a->s.slot - a->s.first_slot + 1;
    uint8_t (*olds)[32] = (uint8_t (*)[32])c.page;         // the page is free here: 7 sectors
    if (na * 32 > 7 * 512) goto out;
    for (uint32_t k = 0; k < na; k++) {
        uint64_t l;
        uint8_t* sec = slot_sector(a->dir, a->s.first_slot + k, &l, c.scratch);
        if (!sec) goto out;
        memcpy(olds[k], sec + ((a->s.first_slot + k) % 16) * 32, 32);
    }
    if (!drop_entry(a, c.scratch, 0, a8)) goto out;
    uint32_t dd_old = 0, dc = 0;
    uint64_t dd_lba = 0;
    uint8_t* dd_sec = NULL;
    if (a_dir && a->dir != b->dir) {     // its ".." now names the new parent
        dc = ent_cluster(&a->s.ent);
        dd_sec = dc ? slot_sector(dc, 1, &dd_lba, c.scratch) : NULL;
        if (dd_sec) {
            fat32_dirent_t* dd = (fat32_dirent_t*)dd_sec + 1;
            if (dd->name[0] == '.' && dd->name[1] == '.') {
                int h = hold(dd_lba, dd_sec, 2, c.scratch);
                if (!h) goto out;
                dd_old = ent_cluster(dd);
                set_cluster(dd, b->dir == fat32_root_cluster ? 0 : b->dir);
                if (h == 2 && !hold_sync(dd_lba, dd_sec)) goto out;
            } else {
                dd_sec = NULL;
            }
        }
    }
    if (b->s.found && !same) {
        uint64_t lba;
        uint8_t* sec = slot_sector(b->dir, b->s.slot, &lba, c.scratch);
        int h = sec ? hold(lba, sec, lba == a8 ? 1 : 3, c.scratch) : 0;
        if (h) {
            fat32_dirent_t* d = &((fat32_dirent_t*)sec)[b->s.slot % 16];
            const fat32_dirent_t* s = &a->s.ent;
            d->attr = s->attr;
            d->crt_time_tenth = s->crt_time_tenth;
            d->crt_time = s->crt_time; d->crt_date = s->crt_date;
            d->wrt_time = s->wrt_time; d->wrt_date = s->wrt_date;
            d->lst_acc_date = s->lst_acc_date;
            d->fst_clus_hi = s->fst_clus_hi; d->fst_clus_lo = s->fst_clus_lo;
            d->file_size = s->file_size;
            if (h == 2 && !hold_sync(lba, sec)) h = 0;
        }
        rc = h ? FSE_OK : FSE_IO;
    } else {
        rc = add_entry(c.w, b, &a->s.ent, last, total, c.page, c.scratch, 3, a8);
    }
    if (rc != FSE_OK) {                  // put the old name back as it was
        if (dd_sec) {
            uint64_t l;
            uint8_t* sec = slot_sector(dc, 1, &l, c.scratch);
            if (sec) {
                int h = hold(l, sec, 2, c.scratch);
                set_cluster((fat32_dirent_t*)sec + 1, dd_old);
                if (h == 2) hold_sync(l, sec);
            }
        }
        slots_put(a->dir, a->s.first_slot, na, (const uint8_t (*)[32])olds, c.scratch, 0, a8, 1);
        goto out;
    }
    if (replaced) free_later(replaced);
    if (__builtin_expect(fcrypt_names, 0)) fcrypt_map_put(b->dir, &b->nm, &a->s.ent, b->path);   // stage 59
    rc = FSE_OK;
out:
    return wend(&c, rc);
}

// Stage 44: the machine key lives in a reserved sector of the partition, not
// in a file, so no path names it and no program can open it. It is the
// second-last of the reserved sectors (the boot sector, FSInfo and their
// backups sit in the first eight); with fewer than 16 there is none to spare.
// buf: one sector, in a page of its own (DMA).
PX_SIDE int fat32_key_sector_io(void* buf, int write) {
    uint32_t reserved = fat32_fat_lba - (uint32_t)fat32_part_lba;
    if (!fat32_fat_lba || reserved < 16) return 0;
    uint64_t lba = (uint64_t)fat32_fat_lba - 2;
    if (write) return ahci_write(lba, 1, (const uint16_t*)buf) && ahci_flush();
    return ahci_read(lba, 1, (uint16_t*)buf);
}

// --- Stage 64: encryption after close ------------------------------------------------
//
// A big save into an open home whose buffer is ours (close's) is encrypted
// in place by other cores (stage 61); since stage 64 the saving core does not
// wait for them. Its directory entry is changed now and held like any other
// (it reaches the disk only after the commit's drain), and the file cache has
// the plain contents, so readers see the new file at once. What is left (the
// tag joined, the end block sealed, the writes sent) is done by the next code
// that holds the fs lock: another save (first thing), a commit (core 0's idle
// loop runs one 2 ms after saves pause, fsync, sync, logout), or a reader
// that goes to the disk for this very file. One such save at a time.
typedef struct behind {
    fcrypt_mac_t m;
    uint8_t key[32], nonce[7];
    uint32_t first, base, len, disk;
    uint64_t gen;
    uint8_t* buf;                // the save's buffer (len bytes; the first base go to the disk)
    uint8_t* t;                  // the last disk - base bytes (end block included)
} behind_t;
PX_BSS_LATE10 static behind_t* bh;
PX_BSS_LATE10 static uint32_t bh_first;   // its first cluster, for readers that hold no lock
#define BH_DONE_MAX 4
PX_BSS_LATE10 static uint8_t* bh_done[BH_DONE_MAX];   // buffers whose writes may still run
PX_BSS_LATE10 static int bh_done_n;
PX_BSS_LATE10 static uint8_t* bh_page;
PX_BSS_LATE10 uint64_t fat32_behind_jobs;
// called through these, so that the optimizer sees the crew code's callers as
// in stage 63 and compiles it the same (its addresses stay put)
PX_BSS_LATE10 static void (*volatile bh_wait_fn)(fcrypt_mac_t*, uint32_t);
PX_BSS_LATE10 static void (*volatile bh_end_fn)(void);
// It may run in core 0's idle loop (an idle commit), whose stack is not kept
// 16-byte aligned, and the vector ChaCha20 code that helps with chunks needs
// that: bh_acall(fn, arg) calls fn(arg) on a 16-byte aligned stack
void bh_acall(void (*fn)(void*), void* arg);
__asm__(".pushsection .pxl_text3,\"ax\",@progbits\n"
        ".globl bh_acall\n"
        ".type bh_acall,@function\n"
        "bh_acall:\n"
        "    push %rbp\n"
        "    mov %rsp, %rbp\n"
        "    and $-16, %rsp\n"
        "    mov %rdi, %rax\n"
        "    mov %rsi, %rdi\n"
        "    call *%rax\n"
        "    mov %rbp, %rsp\n"
        "    pop %rbp\n"
        "    ret\n"
        ".size bh_acall, .-bh_acall\n"
        ".popsection\n");
typedef struct { fcrypt_mac_t* m; uint32_t upto; } bh_join_t;
PX_LATE3 static void bh_join_body(void* a) {
    bh_join_t* j = (bh_join_t*)a;
    if (!bh_wait_fn) { bh_wait_fn = fcrypt_crew_wait; bh_end_fn = fcrypt_crew_end; }
    bh_wait_fn(j->m, j->upto);
    bh_end_fn();
}
PX_LATE3 static void bh_crew_join(fcrypt_mac_t* m, uint32_t upto) {
    bh_join_t j = { m, upto };
    bh_acall(bh_join_body, &j);
}

PX_LATE3 static void bh_free_done(void) {
    for (int i = 0; i < bh_done_n; i++) kfree(bh_done[i]);
    bh_done_n = 0;
}

// The fs lock is held. 1 unless a write could not be sent
PX_LATE3 static void bh_finish_body(void* res);
PX_LATE3 static int fat32_behind_finish(void) {
    if (__builtin_expect(!__atomic_load_n(&bh, __ATOMIC_ACQUIRE), 1)) return 1;
    int ok = 1;
    bh_acall(bh_finish_body, &ok);       // its vector code needs an aligned stack (see bh_acall)
    return ok;
}
PX_LATE3 static void bh_finish_body(void* res) {
    behind_t* b = __atomic_load_n(&bh, __ATOMIC_ACQUIRE);
    if (!bh_page) {
        void* p = pmm_alloc_page();
        if (p) bh_page = (uint8_t*)((uint64_t)p + HHDM_OFFSET);
    }
    bh_crew_join(&b->m, b->base);    // every chunk encrypted, and in the tag
    fcrypt_seal_tail(&b->m, b->key, b->nonce, b->first, b->disk, b->len, b->base, b->t, b->gen);
    int ok = bh_page != NULL && write_chain(b->first, b->buf, b->base, bh_page);
    uint32_t cl = b->first;
    for (uint32_t k = 0; ok && k < b->base / fat32_cluster_bytes; k++) cl = rf_next(cl);
    ok = ok && write_chain_staged(cl, b->t, b->disk - b->base, bh_page);   // copied: t can go now
    if (!ok) fat32_wb_err = 1;
    crypto_wipe_bytes(b->t, b->disk - b->base);
    kfree(b->t);
    crypto_wipe_bytes(b->key, sizeof b->key);
    crypto_wipe_bytes(&b->m, sizeof b->m);
    // the buffer is ciphertext now: it goes back once its writes have ended
    if (bh_done_n == BH_DONE_MAX) {      // (not wdrain: its callers stay as they were)
        if (!ahci_write_drain()) { fat32_wb_err = 1; ok = 0; }
        bh_free_done();
    }
    bh_done[bh_done_n++] = b->buf;
    __atomic_store_n(&bh, NULL, __ATOMIC_RELEASE);
    __atomic_store_n(&bh_first, 0, __ATOMIC_RELEASE);
    kfree(b);
    commit_mark();                       // the drain that frees it comes soon
    *(int*)res = ok;
}

// A save that failed after its job was handed over: nothing of it goes out
PX_LATE3 static void bh_cancel(void) {
    behind_t* b = bh;
    bh_crew_join(&b->m, b->base);    // the other cores are done with the buffer
    crypto_wipe_bytes(b->buf, b->len);
    kfree(b->buf);
    crypto_wipe_bytes(b->t, b->disk - b->base);
    kfree(b->t);
    crypto_wipe_bytes(b, sizeof *b);
    __atomic_store_n(&bh, NULL, __ATOMIC_RELEASE);
    __atomic_store_n(&bh_first, 0, __ATOMIC_RELEASE);
    kfree(b);
}

// A reader about to read the file at cluster from the disk: if it is the save
// still behind, it goes out first (then the disk reads wait for its writes)
PX_LATE3 void fat32_behind_wait(uint32_t cluster) {
    if (__builtin_expect(__atomic_load_n(&bh_first, __ATOMIC_ACQUIRE) != cluster || !cluster, 1)) return;
    process_t* me = fs_sleeper();
    if (me && __atomic_load_n(&fs_holder, __ATOMIC_ACQUIRE) == me) {
        fat32_behind_finish();
        ahci_write_drain();              // its sectors written before they are read
        return;
    }
    int how = fs_lock();
    if (!how) return;
    fat32_behind_finish();
    ahci_write_drain();
    fs_unlock(how);
}


// Stage 64: a save whose encryption still runs on other cores is finished
// first (its writes go out), so that the drain below waits for them too;
// buffers of finished saves go back once the drain is past
PX_LATE3 static int commit_run_late(void) {
    int bok = fat32_behind_finish();
    if (!commit_page) {
        void* p = pmm_alloc_page();
        if (!p) return 0;
        commit_page = (uint8_t*)((uint64_t)p + HHDM_OFFSET);
    }
    int ok = fat_flush(commit_page, 8);
    ok &= wdrain();
    if (hold_n || pfree_n) {
        ok = ok && ahci_flush();                         // level 0 is safe
        for (int lvl = 1; lvl <= 3 && ok; lvl++) {
            int any = 0;
            for (int i = 0; i < hold_n; i++) any |= hold_lvl[i] == lvl;
            if (!any) continue;
            ok = held_out(lvl) && wdrain() && ahci_flush();
        }
        if (ok && pfree_n) {
            for (int i = 0; i < pfree_n; i++) free_chain(pfree[i], commit_page);
            ok = fat_flush(commit_page, 8) && wdrain() && ahci_flush();
        }
        __atomic_add_fetch(&fat32_commits, 1, __ATOMIC_RELAXED);
    }
    hold_n = 0;
    pfree_n = 0;
    gone_n = 0;
    __atomic_store_n(&fat32_commit_due, 0, __ATOMIC_RELEASE);
    bh_free_done();
    return ok && bok;
}

PX_LATE3 static int crypt_write_late3(const char* path, const uint8_t* data, uint32_t len, uint32_t flags) {
    void* given = (flags & FSW_GIFT) ? (void*)data : NULL;
    if (len > FAT32_WRITE_MAX) return give_back(given, FSE_SPACE);
    int st = fcrypt_path(path);
    if (st < 0) {
        write_serial(PX_STR("[VAULT] save refused: a home whose user is not logged in\n"));
        return give_back(given, FSE_PERM);
    }
    wctx_t c;
    int rc = wbegin(&c);
    if (rc != FSE_OK) return give_back(given, rc);
    fat32_behind_finish();               // stage 64: one save behind at a time, and its writes before this one's
    behind_t* bjob = NULL;               // stage 64: this save, if its encryption goes on after close
    own_set(&c, given, len);
    void* plain_own = NULL;              // the plain copy when it is ours (wiped at the end)
    uint32_t plain_len = 0;
    fnode_t* f = &c.w->a;
    dio_t io = { .scratch = c.scratch };
    uint32_t last = 0, total = 0;
    rc = path_resolve(path, f, &io, NEED_AUTO, 0, 1, &last, &total);
    if (rc != FSE_OK) goto out;
    if (f->is_root) { rc = FSE_ISDIR; goto out; }
    rc = FSE_IO;

    uint32_t old_cluster = 0, old_size = 0;
    uint8_t attr = (flags & FSW_ATTR_SET) ? (uint8_t)(flags >> 24) : FAT_ATTR_ARCHIVE;
    if (f->s.found) {
        fat32_dirent_t* d = &f->s.ent;
        if (d->attr & 0x10) { rc = FSE_ISDIR; goto out; }
        if (entry_locked(d, flags)) { rc = FSE_PERM; goto out; }
        if (flags & FSW_EXCL) { rc = FSE_EXISTS; goto out; }
        old_cluster = ent_cluster(d);
        old_size = d->file_size;
        if (d->attr & FCRYPT_SEALED) old_size = fcrypt_size(old_cluster, old_size);   // stage 58
        if (!(flags & FSW_ATTR_SET)) attr = d->attr | FAT_ATTR_ARCHIVE;
    }

    if ((flags & FSW_APPEND) && old_size) {
        const uint8_t* joined = join_old(&c, old_cluster, old_size, data, len, given, &rc);
        if (!joined) goto out;
        data = joined;
        len += old_size;
    }

    uint32_t first = 0, disk = len;
    const uint8_t* plain = data;
    uint8_t nonce[7];
    int cached = 0;                      // the file cache has the plain contents already
    if (st > 0 && len) {
        // stage 58: padded, with its end block. An empty file stays empty
        // (no clusters): sealing it would cost a 4 KB write at every create
        disk = fcrypt_disk_size(len, fat32_cluster_bytes);
        if (!disk) { rc = FSE_SPACE; goto out; }
    }
    attr = (uint8_t)((attr & ~(FCRYPT_MARK | FCRYPT_SEALED)) | (st > 0 && len ? FCRYPT_MARK | FCRYPT_SEALED : 0));
    if (disk) {
        uint32_t n = (disk + fat32_cluster_bytes - 1) / fat32_cluster_bytes;
        first = alloc_chain(n, c.scratch);
        if (!first) { rc = FSE_SPACE; goto out; }
        if (st > 0 && len) {
            // Stage 57: in pieces, each written as soon as it is encrypted,
            // so the disk works while the rest is encrypted. When the buffer
            // is ours (given or joined) the file cache takes its plain copy
            // first and the buffer is encrypted where it is: no second
            // buffer, and nothing plain left to wipe. Stage 58: the file is
            // padded and ends in the end block (fcrypt.h), and its tag goes
            // over every piece.
            uint32_t base = len / fat32_cluster_bytes * fat32_cluster_bytes;
            uint8_t* enc = (uint8_t*)data;
            // A big buffer of ours is encrypted where it is (its tail goes
            // from a buffer of its own, written before the entry); otherwise
            // the whole padded file is made in one new buffer and goes out
            // without waiting, like any save
            int inplace = c.own == data && c.own_len >= len && len >= CRYPT_INPLACE_MIN;
            if (inplace) {
                fcache_put_written(first, len, fat32_cluster_gen(first), data);
                cached = 1;
            } else {
                enc = (uint8_t*)kmalloc(disk);
                if (!enc) { free_chain(first, c.scratch); rc = FSE_SPACE; goto out; }
                plain_own = c.own;       // given or joined: ours to wipe
                plain_len = c.own_len;
                c.own = enc;             // what goes to the disk, freed when its writes end
                c.own_len = disk;
                c.waits = 0;             // the caller's memory is not what is being written
            }
            uint8_t* t = inplace ? (uint8_t*)kmalloc(disk - base) : enc + base;
            uint8_t key[32];
            uint64_t gen = 0;
            if (!t || !fcrypt_begin2(st, first, disk, len, nonce, key, &gen)) {   // logged out meanwhile
                if (inplace && t) kfree(t);
                if (cached) fcache_forget_cluster(first);
                free_chain(first, c.scratch);
                rc = t ? FSE_PERM : FSE_SPACE;
                goto out;
            }
            memset(t, 0, disk - base);
            memcpy(t, data + base, len - base);
            if (inplace) crypto_wipe_bytes((uint8_t*)data + base, len - base);   // its copy is in t
            fcrypt_mac_t m;
            fcrypt_mac_init(&m, key, nonce, first);
            uint32_t cl = first, done = 0, ok = 1;
            int crew = fcrypt_crew_save(&m, key, nonce, first, data, enc, base);   // stage 61: idle cores help
            // Stage 64: with the buffer ours and other cores on it, the save
            // goes on without this core: the rest (the tag, the end block,
            // the writes) is done by the next one to hold the lock (a save,
            // a commit, a reader of this file), and close returns now
            if (crew && inplace && (bjob = (behind_t*)kmalloc(sizeof *bjob)) != NULL) {
                memcpy(&bjob->m, &m, sizeof m);
                memcpy(bjob->key, key, 32);
                memcpy(bjob->nonce, nonce, 7);
                bjob->first = first; bjob->base = base; bjob->len = len; bjob->disk = disk;
                bjob->gen = gen; bjob->buf = (uint8_t*)data; bjob->t = t;
                c.own = NULL;                // the buffer is the job's now
                c.own_len = 0;
                __atomic_store_n(&bh_first, first, __ATOMIC_RELEASE);
                __atomic_store_n(&bh, bjob, __ATOMIC_RELEASE);
                commit_mark();               // a commit comes soon and finishes it
                done = base;                 // nothing more here
                t = NULL;
            }
            while (done < base && ok) {
                uint32_t n = base - done < CRYPT_PIECE ? base - done : CRYPT_PIECE;
                if (crew) {
                    fcrypt_crew_wait(&m, done + n);       // encrypted, and in the tag
                } else {
                    fcrypt_piece(key, nonce, first, data + done, enc + done, n, done);
                    fcrypt_mac_add(&m, enc + done, n);
                }
                ok = write_chain(cl, enc + done, n, c.page);
                done += n;
                for (uint32_t k = 0; ok && k < n / fat32_cluster_bytes; k++) cl = fat32_next_cluster(cl);
            }
            if (crew && !bjob) fcrypt_crew_end();
            if (ok && !bjob) {
                fcrypt_seal_tail(&m, key, nonce, first, disk, len, base, t, gen);
                ok = inplace ? write_chain_staged(cl, t, disk - base, c.page)   // copied: t can go now
                             : write_chain(cl, t, disk - base, c.page);
            }
            crypto_wipe_bytes(&m, sizeof m);
            crypto_wipe_bytes(key, sizeof key);
            if (inplace && t) {
                crypto_wipe_bytes(t, disk - base);
                kfree(t);
            }
            if (!ok) goto out;
            data = enc;
        } else if (!write_chain(first, data, len, c.page)) goto out;
    }

    if (f->s.found) {
        if (!fat_flush(c.page, 7)) goto out;
        uint64_t lba;
        uint8_t* sec = slot_sector(f->dir, f->s.slot, &lba, c.scratch);
        if (!sec) goto out;
        int h = hold(lba, sec, 1, c.scratch);
        if (!h) goto out;
        fat32_dirent_t* d = &((fat32_dirent_t*)sec)[f->s.slot % 16];
        d->attr = attr;
        set_cluster(d, first);
        d->file_size = disk;
        stamp(d, 0);
        if (st > 0 && first) fcrypt_entry_put(d, nonce);
        if (st == 1) fcrypt_map_put(f->dir, &f->nm, d, f->path);     // stage 59: the home's map
        if (h == 2 && !hold_sync(lba, sec)) goto out;
    } else {
        fat32_dirent_t base;
        memset(&base, 0, sizeof base);
        base.attr = attr;
        set_cluster(&base, first);
        base.file_size = disk;
        stamp(&base, 1);
        if (st > 0 && first) fcrypt_entry_put(&base, nonce);
        rc = add_entry(c.w, f, &base, last, total, c.page, c.scratch, 1, 0);
        if (rc != FSE_OK) {
            if (first) free_chain(first, c.scratch);
            goto out;
        }
        if (st == 1) fcrypt_map_put(f->dir, &f->nm, &base, f->path);
    }

    if (old_cluster) free_later(old_cluster);
    if (first && len && !cached) fcache_put_written(first, len, fat32_cluster_gen(first), plain);
    __atomic_add_fetch(&fat32_files_written, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&fat32_bytes_written, len, __ATOMIC_RELAXED);
    rc = FSE_OK;
out:
    if (rc != FSE_OK && bjob && __atomic_load_n(&bh, __ATOMIC_ACQUIRE) == bjob) bh_cancel();   // its chain is not used
    if (rc == FSE_OK && bjob) fat32_behind_jobs++;
    if (rc != FSE_OK && cached && first) fcache_forget_cluster(first);
    if (plain_own) {
        crypto_wipe_bytes(plain_own, plain_len);
        kfree(plain_own);
    }
    return wend(&c, rc);
}

// Stage 65: also the system files' names (fcrypt.h). Each part of the path
// is one of: inside the open home (the home's names, as stage 58-60 had it),
// hidden under the system key (a second search for the name as it is, since
// names from before stage 65 and the signed programs keep theirs), or kept
// as it is (the top folders HOME, SYSTEM, APPS and EFI, each home's folder,
// all below /EFI, and homes that are not open)
PX_LATE3 static int path_resolve_crypt3(const char* path, fnode_t* f, dio_t* io, uint32_t need, int full,
                                       int aliases, uint32_t* last, uint32_t* total, int* rc) {
    const char* t = path;
    if (!crypt_path_tidy(path)) {
        if (fs_path_join(NULL, path, f->buf, FS_PATH_MAX) < 0) return 0;
        t = f->buf;
    }
    int at = fcrypt_home_prefix(t);
    int sys = __atomic_load_n(&fcrypt_sys, __ATOMIC_ACQUIRE);
    if (!at && !(sys && t[1])) return 0;
    if (t != f->buf) {
        int n = 0;
        while (t[n]) n++;
        memcpy(f->buf, t, (size_t)n + 1);
    }
    f->path = f->buf;
    fat_name_t* plain = NULL;
    dsearch_t* s2 = NULL;
    f->dir = fat32_root_cluster;
    f->is_root = 0;
    const char* p = f->path + 1;
    int part = 0, top = 0;
    for (;;) {
        const char* e = p;
        while (*e && *e != '/') e++;
        int leaf = !*e, len = (int)(e - p);
        int hid = at && p - f->path >= at;
        int shid = 0;
        if (!hid && sys) {
            if (!part) top = fcrypt_sys_top(p, len);
            shid = !part ? !top : (top == 0 || top == 3);
        }
        if (hid ? !fcrypt_name_stored(f->dir, p, len, &f->nm)
                : shid ? !fcrypt_sys_name_stored(f->dir, p, len, &f->nm)
                       : !fcrypt_name_plain(f->dir, p, len, &f->nm)) {
            *rc = leaf ? FSE_NAME : FSE_NOENT;
            break;
        }
        if (leaf) {
            if (need == NEED_AUTO) need = (uint32_t)fat_lfn_count(&f->nm) + 1;
            if (!crypt_search(f->dir, &f->s, &f->nm, need, full, aliases && !f->nm.fits83, io, last, total)) { *rc = FSE_IO; break; }
        } else if (!crypt_search(f->dir, &f->s, &f->nm, 0, 0, 0, io, NULL, NULL)) { *rc = FSE_IO; break; }
        int bad = 0;
        for (int pass = 0; (hid || shid) && !f->s.found && !bad && pass < 2; pass++) {
            if (hid ? (!pass ? !__atomic_load_n(&fcrypt_v1names, __ATOMIC_RELAXED)
                             : !(__atomic_load_n(&fcrypt_legacy, __ATOMIC_RELAXED) || fcrypt_name_looks_stored(p, len)))
                    : !pass)
                continue;
            if (!plain) {
                plain = (fat_name_t*)kmalloc(sizeof(fat_name_t) + sizeof(dsearch_t));
                if (!plain) { *rc = FSE_SPACE; bad = 1; break; }
                s2 = (dsearch_t*)(plain + 1);
            }
            if (hid && !pass ? !fcrypt_name_stored_v1(f->dir, p, len, plain) : !fat_name_parse(p, len, plain)) continue;
            if (!crypt_search(f->dir, s2, plain, 0, 0, 0, io, NULL, NULL)) { *rc = FSE_IO; bad = 1; break; }
            if (s2->found) {
                if (leaf) {
                    f->nm = *plain;
                    f->s.slot = s2->slot;
                    f->s.first_slot = s2->first_slot;
                }
                f->s.found = 1;
                f->s.ent = s2->ent;
            }
        }
        if (bad) break;
        if (leaf) { *rc = FSE_OK; break; }
        if (!f->s.found) { *rc = FSE_NOENT; break; }
        if (!(f->s.ent.attr & 0x10)) { *rc = FSE_NOTDIR; break; }
        f->dir = dir_cluster_of(&f->s.ent);
        p = e + 1;
        part++;
    }
    if (plain) kfree(plain);
    return 1;
}

// Stage 65: a name that is not the open home's may be a system one
PX_LATE3 static int list_slot_crypt3(struct lctx* l, uint32_t slot, const fat32_dirent_t* e, int n) {
    fat32_dirent_t d = *e;
    char nm[FCRYPT_NAME_MAX + 1];
    int m = __atomic_load_n(&fcrypt_home_names, __ATOMIC_ACQUIRE) || !__atomic_load_n(&fcrypt_sys, __ATOMIC_ACQUIRE)
            ? fcrypt_name_dec(l->dir, l->name, n, nm, sizeof nm) : 0;
    if (m <= 0 && __atomic_load_n(&fcrypt_sys, __ATOMIC_ACQUIRE)) m = fcrypt_sys_name_dec(l->dir, l->name, n, nm, sizeof nm);
    if (m > 0) { memcpy(l->name, nm, (uint32_t)m + 1); n = m; }
    if (d.attr & FCRYPT_SEALED) d.file_size = fcrypt_size(ent_cluster(&d), d.file_size);
    if (l->fn(l->name, n, &d, slot, l->ctx)) return 1;
    l->next = slot + 1;
    return 0;
}

PX_LATE3 uint32_t fat32_root_dir(void) { return fat32_root_cluster; }

// Stage 65: a system file read whole comes back decrypted (the accounts,
// the consent and home records, the maps: their code reads them this way
// and checks its own format), so a sealed one opens with the system key;
// fcrypt_read_file reads the bytes as they are on the disk and opens them itself
PX_LATE3 uint32_t fat32_read_file_raw(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    return read_file_late(start_cluster, file_size, out);
}
PX_LATE3 static uint32_t read_file_dec(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    uint32_t n = read_file_late(start_cluster, file_size, out);
    if (__builtin_expect(fcrypt_sys, 0) && n == file_size && fcrypt_sys_version(start_cluster)
        && fcrypt_open_buf(start_cluster, n, out) < 0) {
        crypto_wipe_bytes(out, n);
        return 0;
    }
    return n;
}

// Stage 68: the desktop's disk line (gui/desk.c): what `df` counted last
// (free stays 0 until something counted it)
PX_LATE5 void fat32_space_late(uint64_t* free_bytes, uint64_t* total_bytes) {
    *free_bytes = *total_bytes = 0;
    if (!fat32_ready) return;
    if (free_count >= 0) *free_bytes = (uint64_t)free_count * fat32_cluster_bytes;
    *total_bytes = (uint64_t)(fat32_clusters - 2) * fat32_cluster_bytes;
}

// Stage 68: the file system is up (the desktop starts after this)
PX_LATE5 int fat32_up_late(void) { return fat32_ready; }
