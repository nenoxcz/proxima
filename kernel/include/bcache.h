#ifndef PROXIMA_BCACHE_H
#define PROXIMA_BCACHE_H
#include <stdint.h>

// Lock-free sector cache for file system metadata (fs/bcache.c). A cached
// sector is never evicted. The FAT32 writer (fat32.c, under fs_lock) changes
// FAT and directory sectors in place, one aligned word or entry at a time,
// and then writes them to disk; file data goes to fresh clusters
// (copy-on-write). So readers still take no lock at all.

// The 512-byte sector at lba, read from the disk the first time it is
// asked for. NULL if the cache is full or the read failed; the caller then
// reads the sector itself.
const uint8_t* bcache_sector(uint64_t lba);

// Hits, misses and sectors held, for `locks`
void bcache_stats(uint64_t* hits, uint64_t* misses, uint64_t* held);

#endif
