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

// FAT32 driver on the GPT ESP (fs/fat32.c), root directory only
int fat32_init(void);
int fat32_find_file(const char* name, const char* ext,
                    uint32_t* out_cluster, uint32_t* out_size);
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
#define FSE_BUSY   -7   // a sleeping program holds the writer lock (shell only)

// Flags for fat32_write_file
#define FSW_ROOT     0x01   // may change read-only and system files
#define FSW_APPEND   0x02   // add to the end instead of replacing
#define FSW_EXCL     0x04   // fail if the file is already there
#define FSW_ATTR_SET 0x08   // attribute byte in bits 24-31
#define FAT32_WRITE_MAX (4u << 20)

int fat32_stat(const char* name, const char* ext,
               uint32_t* out_cluster, uint32_t* out_size, uint8_t* out_attr);
int fat32_write_file(const char* name, const char* ext,
                     const uint8_t* data, uint32_t len, uint32_t flags);
int fat32_delete(const char* name, const char* ext, uint32_t flags);
int fat32_set_attr(const char* name, const char* ext, uint8_t set, uint8_t clear);
// How many times the cluster was freed (mod 256): with the first cluster
// and size it tells one file apart from a later one in the same place
uint8_t fat32_cluster_gen(uint32_t cluster);
int fat32_stat_gen(const char* name, const char* ext, uint32_t* out_cluster,
                   uint32_t* out_size, uint8_t* out_attr, uint8_t* out_gen);
void fat32_space(uint64_t* free_bytes, uint64_t* total_bytes);
int fat32_split_name(const char* path, char name[9], char ext[4]);
extern uint64_t fat32_files_written, fat32_bytes_written, fat32_clusters_freed;
extern uint64_t fat32_fat_marks, fat32_fat_sectors_out;   // FAT entries changed, FAT sectors written

#endif
