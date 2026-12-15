#ifndef PROXIMA_FCACHE_H
#define PROXIMA_FCACHE_H
#include <stdint.h>

// Whole-file page cache (fs/fcache.c). The disk is read-only, so a file is
// read once for the life of the system and its pages are shared: sys_read
// copies from them, SYS_MAP_FILE and the ELF loader map them straight into
// programs (Zero-copy Hop).
typedef struct fcache_file {
    uint32_t cluster;
    uint32_t size;
    uint32_t npages;
    uint32_t pad;
    uint64_t phys[];      // physical address of each page of the file
} fcache_file_t;

// The cached file, read from disk on first use. NULL if the cache is full
// or the read failed; the caller then reads the file itself.
const fcache_file_t* fcache_get(uint32_t cluster, uint32_t size);
// The same, for a program in a system call holding no lock: may sleep
const fcache_file_t* fcache_get_wait(uint32_t cluster, uint32_t size, int may_sleep);

// Copy len bytes from offset off. Returns the bytes copied.
uint32_t fcache_copy(const fcache_file_t* f, uint32_t off, void* dst, uint32_t len);

void fcache_stats(uint64_t* files, uint64_t* pages, uint64_t* hits);

#endif
