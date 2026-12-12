#ifndef PROXIMA_BCACHE_H
#define PROXIMA_BCACHE_H
#include <stdint.h>

// Lock-free sector cache for file system metadata (fs/bcache.c). The disk
// is read-only, so a cached sector never changes and is never evicted:
// readers take no lock at all.

// The 512-byte sector at lba, read from the disk the first time it is
// asked for. NULL if the cache is full or the read failed; the caller then
// reads the sector itself.
const uint8_t* bcache_sector(uint64_t lba);

// Hits, misses and sectors held, for `locks`
void bcache_stats(uint64_t* hits, uint64_t* misses, uint64_t* held);

#endif
