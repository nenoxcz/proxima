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
// Stage 49 (Dev Hop): abilities and devices as handles
#define SYS_H_CAP       86   // abilities (CAP_LENDABLE), rights: a handle that lends them
#define SYS_H_DEV       87   // device kind, rights: a device handle (console only: CAP_ADMIN)
#define SYS_H_DEVIO     88   // h, px_devio_t*: read keys or pointer moves, capture the screen
#define SYS_H_PROC      89   // pid, rights: handle to that running program (stage 51: needs CAP_KILL)
// Stage 55 (Ask Hop): ask the person at the console (consent.h)
#define SYS_ASK         90   // kind (ASK_NET, ASK_DIR, ASK_DEV), path, rights or device: 0 or a handle
#define SYS_H_END       91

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
#define KO_CAP      7       // abilities lent: whoever holds it (H_READ) may use them
#define KO_DEV      8       // a device: keys, pointer, screen

// Abilities a KO_CAP handle can lend: the ones the gate checks for each call
#define CAP_LENDABLE  (CAP_FS_READ | CAP_FS_WRITE | CAP_NET | CAP_SPAWN | CAP_KILL)   // stage 51: + start, stop

// Device kinds (SYS_H_DEV)
#define DEV_KEYS     1      // typed keys, while it has the input focus
#define DEV_POINTER  2      // mouse moves and buttons, the same way
#define DEV_SCREEN   3      // H_READ: capture what the screen shows
#define DEV_CAMERA   4      // no driver yet: -PX_ENODEV
#define DEV_MIC      5      // no driver yet: -PX_ENODEV

// SYS_H_DEVIO ops
#define DIO_INFO     1      // kind, w, h (screen), len: what waits to be read
#define DIO_READ     2      // keys: bytes; pointer: px_ptr_ev_t records; waits up to timeout ms
#define DIO_CAPTURE  3      // screen: x, y, w, h to buf (32-bit pixels, len bytes of room)
#define DIO_RELEASE  4      // give the input focus back to the console

typedef struct {
    uint32_t op;
    uint32_t kind;          // DIO_INFO: out
    int32_t  x, y, w, h;    // DIO_CAPTURE: in; DIO_INFO: w, h out
    uint64_t buf;
    uint32_t len;           // room in buf; DIO_INFO: bytes waiting
    uint32_t timeout_ms;    // DIO_READ: 0 waits forever
} px_devio_t;

typedef struct { int16_t dx, dy; uint16_t buttons, pad; } px_ptr_ev_t;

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
#define SPAWN_ARGS    0x2   // stage 72: the record goes on with px_spawn_args_t (a Windows program's command line)

typedef struct {
    uint32_t flags;
    uint32_t caps;          // abilities it may keep (and'ed with the parent's)
    int32_t  jail;          // with SPAWN_JAIL: index into handles
    uint32_t nh;
    int32_t  handles[SPAWN_MAX_H];   // copied to the child (need H_TRANSFER)
    uint32_t rights[SPAWN_MAX_H];    // and narrowed to these
} px_spawn_t;
typedef struct {
    px_spawn_t o;
    uint64_t args;           // with SPAWN_ARGS: the command line (UTF-8, at most 511 bytes)
} px_spawn_args_t;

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
void handle_desk_give(struct process* c);                  // stage 68: keys, pointer, screen for the desktop
void app_finish(struct process* c);                       // stage 44: entitlements and its folder, before it runs
// Stage 49 (Dev Hop)
int px_gate_more(struct process* g, uint32_t need);       // the gate refused: do lent abilities cover it? 1 yes
extern volatile uint32_t px_dev_focus;                    // 1: a program has the keys, 2: the pointer
int handle_key_in(char c);                                // interrupt: 1 if a program took the key
int handle_desktop_key(uint8_t code);                     // extended keys for an opted-in desktop
int handle_ptr_in(int dx, int dy, int buttons);           // interrupt: 1 if a program took the move
void handle_attention(void);                              // F12: the keys and pointer come back to the console
void handle_attention_desk(void);   // stage 68: F12 from the keyboard: handle_attention, then the desktop
void handle_key_route(char c);                            // keyboard interrupt: the terminal or the focus
void handle_ptr_route(int dx, int dy, int buttons);       // mouse interrupt: the window manager or the focus
int handle_shell_word(const char* w);                     // "+keys" etc. before a program in `run`
void handle_shell_give(struct process* c);                // the devices named, as its start handles

#endif
