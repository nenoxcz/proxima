#ifndef PROXIMA_SYSCALL_H
#define PROXIMA_SYSCALL_H
#include <stdint.h>
#include "idt.h"

// System call numbers (RAX). Arguments in RDI, RSI, RDX; result in RAX.
#define SYS_WRITE      1
#define SYS_EXIT       2
#define SYS_OPEN       3
#define SYS_READ       4
#define SYS_CLOSE      5
#define SYS_SLEEP      6
#define SYS_GETCPU     7
#define SYS_UPTIME_MS  8
#define SYS_GETPID     9
#define SYS_YIELD     10
#define SYS_MAP_FILE  11
#define SYS_BATCH     12
#define SYS_COUNT     13

#define BATCH_MAX     64

#ifndef __ASSEMBLER__
// One entry of SYS_BATCH: nr and up to three arguments in, the result out
typedef struct {
    uint64_t nr, a, b, c, ret;
} sys_batch_t;
#endif

#ifndef __ASSEMBLER__
// syscall/syscall.c
void syscall_handler(struct regs* r);
void syscall_init(void);
int user_range_ok(uint64_t addr, uint64_t len, int write);
extern volatile int syscall_serial_echo;
#endif

#endif
