// Key Hop (stage 42): handles. A process holds kernel objects only through
// its own handle table; what it may do with each is in the handle's rights.
#ifndef PROXIMA_HANDLE_H
#define PROXIMA_HANDLE_H
#include <stdint.h>
#include "idt.h"

struct process;

// Numbers past the main table: syscall_handler hands them to sys_other
// (sched/handle.c), so the main table and its dispatch stay as they were
#define SYS_H_BASE      64
#define SYS_H_DIR       64   // path, rights: handle to that folder and all below it
#define SYS_H_RESTRICT  65   // h, rights, ttl ms (0: no limit): a new handle, never more rights
#define SYS_H_CLOSE     66   // h
#define SYS_H_INFO      67   // h, px_hinfo_t*
#define SYS_H_REVOKE    68   // h: every handle to its object, in every process, stops working
#define SYS_H_AT        69   // dir h, relative path, op | arg << 8: what op returns
#define SYS_H_SPAWN     70   // path, px_spawn_t*: handle to the new process
#define SYS_H_START     71   // i: this process's i-th start handle
#define SYS_H_WAIT      72   // process h, timeout ms: 0 it exited, 1 it was killed
#define SYS_H_KILL      73   // process h
#define SYS_CHAN_CREATE 74   // int[2]: two ends of a channel
#define SYS_CHAN_SEND   75   // h, px_msg_t*: moves the message's handles to the other end
#define SYS_CHAN_RECV   76   // h, px_msg_t*, timeout ms: bytes; handles land in this table
#define SYS_GETRANDOM   77   // buf, n (at most 256): n random bytes (stage 43)
#define SYS_APP_INFO    78   // px_appinfo_t*: who this program is (stage 44, app.h)
#define SYS_APP_KEY     79   // context, its length (<= 64), out[32]: this app's key for it
// Stage 47 (Pass Hop): files and connections as handles
#define SYS_H_FILE      80   // folder h or 0, path, rights: handle to that one file
#define SYS_H_FOPEN     81   // file h, mode (HF_READ, HF_REPLACE, HF_APPEND): fd
#define SYS_H_FDMOVE    82   // fd, rights: the open file leaves the fd table for a handle
#define SYS_H_FDTAKE    83   // h: that open file in a new fd here (once)
#define SYS_H_TCPMOVE   84   // tcp socket, rights: the connection or listener goes into a handle
#define SYS_H_TCPTAKE   85   // h: that socket, owned here from now on (once)
#define SYS_H_END       86

// Rights
#define H_READ      0x001   // folder: open, list, stat; channel: receive; file: open to read
#define H_WRITE     0x002   // folder: create, delete, make folders; channel: send; file: write
#define H_EXEC      0x004   // folder: start programs from it
#define H_TRANSFER  0x008   // may go to another process (channel, spawn)
#define H_DUP       0x010   // may be copied (restrict, spawn)
#define H_REVOKE    0x020   // may end every handle to its object
#define H_WAIT      0x040   // process: wait for it
#define H_KILL      0x080   // process: stop it
#define H_ALL       0x0FF

// Kinds
#define KO_DIR      1
#define KO_PROC     2
#define KO_CHAN     3
#define KO_FILE     4       // one file, by path (opened again each time)
#define KO_FD       5       // an open file on its way to another process
#define KO_TCP      6       // a TCP connection or listener on its way

// SYS_H_FOPEN modes
#define HF_READ     0
#define HF_REPLACE  1
#define HF_APPEND   2

// SYS_H_AT ops (low byte of the third argument; the rest is the op's argument)
#define HAT_OPEN    1       // read: fd
#define HAT_CREATE  2       // arg 0 replace, 1 append: fd
#define HAT_STAT    3       // arg: px_stat_t* in the fourth argument (r10)
#define HAT_UNLINK  4
#define HAT_MKDIR   5
#define HAT_RMDIR   6

typedef struct {
    uint32_t kind, rights;
    uint64_t ms_left;       // until it expires, ~0 for never
} px_hinfo_t;

#define SPAWN_MAX_H   8
#define SPAWN_JAIL    0x1   // jail: handles[jail] is a folder the child is kept inside

typedef struct {
    uint32_t flags;
    uint32_t caps;          // abilities it may keep (and'ed with the parent's)
    int32_t  jail;          // with SPAWN_JAIL: index into handles
    uint32_t nh;
    int32_t  handles[SPAWN_MAX_H];   // copied to the child (need H_TRANSFER)
    uint32_t rights[SPAWN_MAX_H];    // and narrowed to these
} px_spawn_t;

#define MSG_MAX_BYTES 4096
#define MSG_MAX_H     8
typedef struct {
    uint64_t buf;           // bytes
    uint32_t len;           // send: bytes in buf; recv: room in buf
    uint32_t nh;            // send: handles to move; recv: in room, out how many came
    uint64_t handles;       // int32_t array
} px_msg_t;

// Folder a jailed process is kept in; checked by every path call
struct pgate;
void sys_other(struct regs* r);    // any call the main table lacks
int handle_jail_ok(struct pgate* pg, const char* path);   // path: absolute, normalized
void handle_process_gone(struct process* p);              // leader reaped (proc_lock held)
void app_finish(struct process* c);                       // stage 44: entitlements and its folder, before it runs

#endif
