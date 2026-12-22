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
#define SYS_CREATE    13   // path, mode (0 replace, 1 append): fd to write to
#define SYS_FWRITE    14   // fd, buf, len
#define SYS_UNLINK    15   // path
#define SYS_WHOAMI    16   // uid | abilities << 32
#define SYS_DROPCAP   17   // abilities to give up: the ones left
#define SYS_UDP_SEND  18   // ip, port << 16 | from port, buf (len in r10... see net)
#define SYS_UDP_RECV  19
#define SYS_PING      20   // ip, timeout ms: round trip in microseconds
#define SYS_RING_SETUP 21  // ring address (4 KB aligned, in the program's memory), 0 to drop it
#define SYS_RING_ENTER 22  // run what is waiting in the ring: how many ran
#define SYS_TCP_CONNECT 23 // ip | port << 32, timeout ms: handle
#define SYS_TCP_LISTEN 24  // port: handle
#define SYS_TCP_ACCEPT 25  // handle, timeout ms: new handle (peer ip | port << 32 in r8)
#define SYS_TCP_SEND  26   // handle, buf, len: bytes queued
#define SYS_TCP_RECV  27   // handle, buf, max | timeout ms << 32: bytes, 0 once the peer closed
#define SYS_TCP_CLOSE 28   // handle
#define SYS_MEM_MAP   29   // bytes: address of that many zeroed bytes (whole pages)
#define SYS_THREAD_CREATE 30 // entry, stack top, arg: thread id
#define SYS_THREAD_EXIT 31 // end this thread (the first thread ends the process)
#define SYS_FUTEX_WAIT 32  // addr, expected, timeout ms (0: no limit): sleep while *addr == expected
#define SYS_FUTEX_WAKE 33  // addr, count: how many woke
#define SYS_NCPU      34   // cores online
#define SYS_SET_FS    35   // thread pointer (FS base) for this thread
#define SYS_VM_MAP    36   // addr (with PX_VM_FIXED), len, prot: address of zeroed memory
#define SYS_VM_UNMAP  37   // addr, len
#define SYS_VM_PROTECT 38  // addr, len, prot
#define SYS_SEEK      39   // fd, offset, whence (0 set, 1 current, 2 end): new offset
#define SYS_CLOCK     40   // 0 real time, 1 time since boot: nanoseconds
#define SYS_FSTAT     41   // fd, px_stat_t*: size and kind
#define SYS_CONSOLE_WRITE 42 // buf, len: bytes to the terminal (no NUL needed)
#define SYS_MKDIR     43   // path
#define SYS_RMDIR     44   // path (an empty directory)
#define SYS_RENAME    45   // from, to
#define SYS_STAT      46   // path, px_stat_t*
#define SYS_READDIR   47   // fd of a directory, buf, len: bytes of px_dirent_t records (0 at the end)
#define SYS_CHDIR     48   // path
#define SYS_GETCWD    49   // buf, len: length of the path (without NUL)
#define SYS_FSYNC     50   // fd (-1: every file): saves so far are safe from a power cut
#define SYS_COUNT     51

// prot bits for SYS_VM_MAP and SYS_VM_PROTECT (memory is always readable)
#define PX_VM_WRITE   0x1
#define PX_VM_FIXED   0x2
#define PX_VM_SMALL   0x4   // 4 KB pages only: a thread stack touches only its top
#define PX_VM_EXEC    0x8   // runnable; never together with PX_VM_WRITE (W^X)

typedef struct {
    uint64_t size;
    uint32_t kind;          // 1 regular file, 2 terminal, 3 directory
    uint32_t attr;          // FAT attributes
} px_stat_t;

// One entry from SYS_READDIR (records are 8-byte aligned, reclen apart)
typedef struct {
    uint64_t ino;           // its first cluster (or a number from its place)
    uint32_t next;          // where to go on from (the fd's offset after it)
    uint16_t reclen;
    uint8_t type;           // 1 file, 3 directory
    uint8_t namelen;        // bytes of name before the NUL (names up to 255 bytes)
    char name[];
} px_dirent_t;

// Errors (negative results)
#define PX_EPERM   13      // the gate refused: an ability is missing
#define PX_ENOENT   2
#define PX_ENOSPC  28
#define PX_EIO      5
#define PX_EINVAL  22
#define PX_EAGAIN  11      // futex: the word no longer held the value
#define PX_ENOMEM  12
#define PX_EBADF    9
#define PX_EFULL   24
#define PX_ETIMEDOUT 110
#define PX_EBUSY   16
#define PX_EEXIST  17
#define PX_ENOTDIR 20
#define PX_EISDIR  21
#define PX_ERANGE  34
#define PX_ENAMETOOLONG 36
#define PX_ENOTEMPTY 39
#define PX_EINTR    4      // the program is being stopped
#define PX_ENODEV  19      // no such device (stage 49)

#define BATCH_MAX     64
#define RING_SLOTS    64       // a power of two: slot = index & (RING_SLOTS-1)

#ifndef __ASSEMBLER__
// One entry of SYS_BATCH: nr and up to three arguments in, the result out
typedef struct {
    uint64_t nr, a, b, c, ret;
} sys_batch_t;

// Ring Hop: a page in the program's own memory. The program fills
// slot[head % RING_SLOTS] and then moves head on; the kernel runs slots
// from tail to head, writes each ret and moves tail on. The program reads
// a result once tail has passed its slot.
typedef struct {
    volatile uint32_t head;     // written by the program
    volatile uint32_t tail;     // written by the kernel
    uint64_t pad;
    sys_batch_t slot[RING_SLOTS];
} sys_ring_t;
_Static_assert(sizeof(sys_ring_t) <= 4096, "ring must fit one page");
#endif

#ifndef __ASSEMBLER__
// syscall/syscall.c
void syscall_handler(struct regs* r);
void syscall_init(void);
int user_range_ok(uint64_t addr, uint64_t len, int write);
extern volatile int syscall_serial_echo;
extern uint64_t syscall_denied;
struct process;
void syscall_close_all(struct process* p);
#endif

#endif
