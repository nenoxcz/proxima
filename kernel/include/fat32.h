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

// Read-only FAT32 driver on the GPT ESP (fs/fat32.c)
int fat32_init(void);
int fat32_find_file(const char* name, const char* ext,
                    uint32_t* out_cluster, uint32_t* out_size);
uint32_t fat32_read_file(uint32_t start_cluster, uint32_t file_size, uint8_t* out);
int fat32_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys);
void fat32_list_root(void);
int fat32_for_each_root_entry(void (*cb)(const fat32_dirent_t* entry, void* ctx), void* ctx);

#endif
