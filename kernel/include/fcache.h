#ifndef PROXIMA_FCACHE_H
#define PROXIMA_FCACHE_H
#include <stdint.h>

// Whole-file page cache (fs/fcache.c). sys_read copies from its pages,
// SYS_MAP_FILE and the ELF loader map them straight into programs
// (Zero-copy Hop). Each holder keeps a reference and lets it go with
// fcache_put; the pages go back when the last one does.
typedef struct fcache_file {
    uint32_t cluster;
    uint32_t size;
    uint32_t npages;
    uint32_t refs;        // the table, open files, mappings, programs
    uint64_t phys[];      // physical address of each page of the file
} fcache_file_t;

// The cached file (cluster, size and the cluster's generation from
// fat32_stat_gen), read from disk on first use, with a reference for the
// caller. NULL if the cache has no room, the read failed or the file was
// replaced since it was looked up; the caller then reads the file itself.
const fcache_file_t* fcache_get(uint32_t cluster, uint32_t size, uint8_t gen);
// The same, for a program in a system call holding no lock: may sleep
const fcache_file_t* fcache_get_wait(uint32_t cluster, uint32_t size, uint8_t gen, int may_sleep);
void fcache_hold(const fcache_file_t* f);    // one more reference
void fcache_put(const fcache_file_t* f);     // let one go (NULL is fine)

// A file just written at cluster: keep its bytes for the next reader
void fcache_put_written(uint32_t cluster, uint32_t size, uint8_t gen, const uint8_t* data);
// The chain starting at cluster was freed (fat32.c)
void fcache_forget_cluster(uint32_t cluster);

// Copy len bytes from offset off. Returns the bytes copied.
uint32_t fcache_copy(const fcache_file_t* f, uint32_t off, void* dst, uint32_t len);

void fcache_stats(uint64_t* files, uint64_t* pages, uint64_t* hits);
void fcache_stats2(uint64_t* evicted, uint64_t* written, uint64_t* limit_pages);

#endif
