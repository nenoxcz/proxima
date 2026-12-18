#ifndef PROXIMA_RANDOM_H
#define PROXIMA_RANDOM_H
#include <stdint.h>
#include <stddef.h>

// Kernel random numbers (arch/random.c): ChaCha20, seeded at boot
extern int random_hw;                  // 2 RDSEED, 1 RDRAND, 0 timing only
void random_init(void);
void random_bytes(void* buf, size_t n);
uint64_t random_u64(void);

#endif
