// Glass Hop (stage 68): what the desktop (user/desk, DESKTOP.ELF) asks of
// the kernel. One call, SYS_DESK: rdi = op, rsi = the screen handle, rdx =
// the op's record. Only the program holding a screen handle may call it,
// and only the one that took the screen (DESK_OWN) may draw on it, read the
// console or type into it. Shared by the kernel and the desktop.
#ifndef PROXIMA_PXDESK_H
#define PROXIMA_PXDESK_H
#include <stdint.h>

#define SYS_DESK 121

#define DESK_OWN     1   // take the screen: the kernel stops drawing it until this program ends
#define DESK_PRESENT 2   // px_desk_rect_t: copy a rectangle of the program's picture to the screen
#define DESK_TEXT    3   // px_desk_text_t: what the console printed after pos (waits up to timeout)
#define DESK_TYPE    4   // px_desk_text_t (buf, len): keys for the console's shell, as if typed
#define DESK_INFO    5   // px_desk_info_t: cores, memory, uptime, network, disk, accounts
#define DESK_PROCS   6   // px_desk_text_t (buf, len = room): px_desk_proc_t records; returns the count
#define DESK_WAIT    7   // px_desk_text_t (pos, timeout_ms): until keys, a pointer move or text after pos;
                         // returns DESK_W_* bits, 0 when the time ran out
#define DESK_LINE    8   // px_desk_text_t (buf, len): the line the console is writing now
#define DESK_W_KEYS 1
#define DESK_W_PTR  2
#define DESK_W_TEXT 4

typedef struct {
    uint64_t buf;            // the whole picture, 32-bit pixels (0x00RRGGBB)
    uint32_t stride;         // pixels from one row of buf to the next
    int32_t x, y, w, h;      // the part to show (screen coordinates = picture coordinates)
} px_desk_rect_t;

typedef struct {
    uint64_t buf;
    uint32_t len;            // bytes of room (TEXT, PROCS) or to type (TYPE)
    uint32_t timeout_ms;     // TEXT: 0 answers at once
    uint64_t pos;            // TEXT: in, the stream position read so far; out, the new one
} px_desk_text_t;

#define DESK_MAX_CPU 16
#define DESK_NAME 16

typedef struct {
    uint32_t cpus, online;
    uint32_t load[DESK_MAX_CPU];   // busy %, each core
    uint64_t mem_total, mem_free;  // bytes
    uint64_t uptime_ms;
    uint64_t disk_total, disk_free;   // bytes
    uint32_t ip, net_up;           // net_up: the network card is there and DHCP answered
    uint64_t rx, tx;               // packets
    uint32_t users;                // accounts on this disk (0: the console is root)
    uint32_t locked;               // the console waits for a login
    uint32_t prompting;            // the console waits for a password
    uint32_t asking;               // a program's question (consent) waits for y or n
    uint32_t session_uid;
    char session[DESK_NAME];       // the logged-in account ("" when none)
    char names[4][DESK_NAME];      // the first accounts, for the lock screen
    uint32_t procs;                // programs running
    uint32_t stage;                // the kernel's stage number
    uint64_t text_pos;             // where the console stream is now
} px_desk_info_t;

typedef struct {
    int32_t pid, cpu;              // cpu -1: not on a core now
    uint32_t state;                // 0 ready, 1 running, 2 sleeping
    uint32_t uid, usage, demand;   // usage, demand: % of a core
    uint64_t run_ms;
    char name[16];
} px_desk_proc_t;

#endif
