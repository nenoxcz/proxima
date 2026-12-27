#ifndef PROXIMA_FAT32_H
#define PROXIMA_FAT32_H
#include <stdint.h>

// On-disk FAT32 short directory entry
typedef struct {
    uint8_t  name[8];
    uint8_t  ext[3];
    uint8_t  attr;
    uint8_t  nt_reserved;
    uint8_t  crt_time_tenth;
    uint16_t crt_time;
    uint16_t crt_date;
    uint16_t lst_acc_date;
    uint16_t fst_clus_hi;
    uint16_t wrt_time;
    uint16_t wrt_date;
    uint16_t fst_clus_lo;
    uint32_t file_size;
} __attribute__((packed)) fat32_dirent_t;

// FAT32 driver on the GPT ESP (fs/fat32.c). Paths are "/dir/sub/name"
// (UTF-8, long names, '/' or '\\' between parts, no case for ASCII).
int fat32_init(void);
int fat32_find_file(const char* path, uint32_t* out_cluster, uint32_t* out_size);
uint32_t fat32_read_file(uint32_t start_cluster, uint32_t file_size, uint8_t* out);
int fat32_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys);
void fat32_list_root(void);
int fat32_for_each_root_entry(void (*cb)(const fat32_dirent_t* entry, void* ctx), void* ctx);

// Attribute bits
#define FAT_ATTR_RO      0x01
#define FAT_ATTR_HIDDEN  0x02
#define FAT_ATTR_SYS     0x04
#define FAT_ATTR_ARCHIVE 0x20

// Results of the writing calls
#define FSE_OK      0
#define FSE_IO     -1
#define FSE_NAME   -2
#define FSE_SPACE  -3
#define FSE_PERM   -4
#define FSE_NOENT  -5
#define FSE_EXISTS -6
extern uint64_t fs_lock_sleeps, fs_lock_busy;   // for `locks`
#define FSE_BUSY   -7   // a sleeping program holds the writer lock (shell only), or the root
#define FSE_ISDIR  -8
#define FSE_NOTDIR -9
#define FSE_NOTEMPTY -10

// Flags for fat32_write_file
#define FSW_ROOT     0x01   // may change read-only and system files
#define FSW_APPEND   0x02   // add to the end instead of replacing
#define FSW_EXCL     0x04   // fail if the file is already there
#define FSW_ATTR_SET 0x08   // attribute byte in bits 24-31
#define FSW_GIFT     0x10   // data is kmalloc'd and now the file system's (freed when written)
#define FAT32_WRITE_MAX (4u << 20)

// Files only (0 for a directory or nothing)
int fat32_stat(const char* path, uint32_t* out_cluster, uint32_t* out_size, uint8_t* out_attr);
int fat32_write_file(const char* path, const uint8_t* data, uint32_t len, uint32_t flags);
// Stage 54: what callers use, so a save inside a keyed home is encrypted (fcrypt.h)
int fat32_save(const char* path, const uint8_t* data, uint32_t len, uint32_t flags);
int fat32_delete(const char* path, uint32_t flags);
int fat32_set_attr(const char* path, uint8_t set, uint8_t clear);
int fat32_mkdir(const char* path, uint32_t flags);
int fat32_rmdir(const char* path, uint32_t flags);
int fat32_rename(const char* from, const char* to, uint32_t flags);

// Files and directories (a directory's cluster is where its entries start)
typedef struct { uint32_t cluster, size; uint8_t attr, gen; } fat32_info_t;
int fat32_lookup(const char* path, fat32_info_t* out, int want_gen);

// The entries of the directory at cluster dir, from slot from on: fn gets
// each name (UTF-8, its long name when it has one) and its 8.3 entry; it
// returns 1 to stop before taking that one. "." and ".." and the volume
// label are left out. fn(NULL, ...) means start over (a writer changed the
// directory). *next: the slot to go on from.
typedef int (*fat32_list_fn)(const char* name, int len, const fat32_dirent_t* d,
                             uint32_t slot, void* ctx);
int fat32_list_dir(uint32_t dir, uint32_t from, fat32_list_fn fn, void* ctx, uint32_t* next);
// How many times the cluster was freed (mod 256): with the first cluster
// and size it tells one file apart from a later one in the same place
uint8_t fat32_cluster_gen(uint32_t cluster);
int fat32_key_sector_io(void* buf, int write);   // stage 44: machine key sector
int fat32_stat_gen(const char* path, uint32_t* out_cluster,
                   uint32_t* out_size, uint8_t* out_attr, uint8_t* out_gen);
void fat32_space(uint64_t* free_bytes, uint64_t* total_bytes);
extern uint64_t fat32_files_written, fat32_bytes_written, fat32_clusters_freed;
extern uint64_t fat32_fat_marks, fat32_fat_sectors_out;   // FAT entries changed, FAT sectors written

// Name cache hits and misses (lookups by readers), for the locks command
void fat32_name_cache_stats(uint64_t* hits, uint64_t* misses);

// Order Hop: changed directory sectors wait in memory and go out in order
// (data and FAT, cache flush, entries, cache flush, freed space back)
extern volatile int fat32_commit_due;
extern uint64_t fat32_commits, fat32_held_out, fat32_closes_quick;
extern int fat32_wb_err;
int fat32_fsync(void);
int fat32_idle_commit(void);   // core 0's idle loop, 1 if it ran
int fat32_sync(void);
void fat32_behind_wait(uint32_t cluster);   // stage 64: a save of this file still being encrypted goes out first          // everything on the disk now

#endif
