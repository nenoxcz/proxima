// Stage 73 (Window Hop): programs' windows on the desktop. Shared by the
// kernel (kernel/sched/wnd.c), the desktop (user/desk/progwin.c) and
// Proxima's user32/gdi32 (win/user32.c).
//
// A program asks the kernel for a window (WND_CREATE). The kernel makes its
// picture, nbuf frames of w x h 32-bit pixels (0x00RRGGBB, the layout of a
// Windows 32-bit DIB), in memory that is mapped into the program and, when
// the desktop asks for it, into the desktop too: nothing is copied between
// them. The program draws into a frame and calls WND_PRESENT; the desktop
// shows the newest presented frame and answers with WND_EV_FRAME. What the
// person does with the window (keys, the pointer, the close button, a new
// size) comes back to the program as events (WND_EVENTS).
//
// The window shows the program's own name from the kernel beside the title
// the program chose, so a program can't pass itself off as another.
#ifndef PROXIMA_PXWND_H
#define PROXIMA_PXWND_H
#include <stdint.h>

#define SYS_WND 122                 // rdi: op, then rsi, rdx, r10

// For programs
#define WND_CREATE   1   // rsi: px_wnd_new_t* (in and out): the window's id (> 0) or -error
#define WND_SET      2   // rsi: id, rdx: px_wnd_new_t*, r10: WND_SET_* bits; a new size makes new frames (va out)
#define WND_PRESENT  3   // rsi: id, rdx: px_wnd_present_t*: frames shown so far (the desktop's count)
#define WND_EVENTS   4   // rsi: id or 0 (every window of this program), rdx: px_wnd_evbuf_t*: events taken
#define WND_DESTROY  5   // rsi: id
#define WND_SCREEN   6   // rsi: px_wnd_screen_t* out: the screen's size, the pointer, whether a desktop shows windows

#define WND_SET_TITLE 0x1
#define WND_SET_SIZE  0x2
#define WND_SET_SHOW  0x4
#define WND_SET_POS   0x8

#define WND_F_SHOWN   0x1   // on the screen (else made but hidden)
#define WND_F_POPUP   0x2   // no title bar (a game's full-window picture)
#define WND_F_NOSIZE  0x4   // the person can't resize it
#define WND_F_AUDIO   0x8   // stage 81: never shown; its memory is a px_wnd_audio_t that the desktop plays

#define WND_MAX_W 4096
#define WND_MAX_H 4096
#define WND_MAX_BUF 3

typedef struct {
    int32_t x, y;            // where the program asks for it (the desktop may move it); -1: anywhere
    uint32_t w, h;           // the picture (the client area), pixels
    uint32_t nbuf;           // frames (1 to WND_MAX_BUF)
    uint32_t flags;          // WND_F_*
    char title[64];          // UTF-8
    // out
    uint64_t va;             // frame i is at va + i * stride * h * 4
    uint32_t stride;         // pixels from one row to the next
    uint32_t id;
} px_wnd_new_t;

typedef struct {
    uint32_t buf;            // which frame
    int32_t x, y, w, h;      // what changed in it (w == 0: all)
    uint32_t wait;           // 1: don't run more than 2 frames ahead of the screen (waits up to 100 ms)
} px_wnd_present_t;

// Stage 81 (Sound Hop): a program's sound. A window made with WND_F_AUDIO
// (and not WND_F_SHOWN) is never drawn: its memory starts with this header,
// then `cap` stereo frames of signed 16-bit samples at 48 kHz, a ring that
// the program writes and the desktop reads and mixes with its own sound
// (nothing goes through the kernel but the mapping). wr and rd count frames
// from the start; the program writes at wr % cap while wr - rd < cap.
#define PXAU_MAGIC 0x55415850u      // "PXAU"
#define PXAU_DATA  4096             // where the samples start
typedef struct {
    uint32_t magic, rate, chans, cap;   // 48000, 2, frames the ring holds
    volatile uint32_t wr, rd;           // the program moves wr, the desktop rd
    volatile uint32_t vol;              // 0..65536 (unity)
    volatile uint32_t playing;          // 0: the desktop skips it (and leaves rd)
    volatile uint32_t underruns;        // the desktop counts reads that found it short
    uint32_t pad[7];
} px_wnd_audio_t;

// Events, to the program
enum {
    WND_EV_KEY = 1,          // key: scan (set 1, 0xE0 prefix as 0x100 | code), down, ch
    WND_EV_CHAR,             // ch: a character typed (UTF-32)
    WND_EV_MOUSE,            // x, y (in the picture), buttons (1 left, 2 right, 4 middle), wheel
    WND_EV_CLOSE,            // the close button
    WND_EV_SIZE,             // x, y: the picture's new size the person asks for
    WND_EV_FOCUS,            // down: 1 got the keys, 0 lost them
    WND_EV_FRAME,            // a presented frame is on the screen (scan: the frame count)
    WND_EV_SHOW,             // down: 1 shown, 0 minimized
    WND_EV_MOVE,             // x, y: where the picture's top left is on the screen now
};
typedef struct {
    uint32_t id;             // the window
    uint16_t kind, down;
    uint32_t scan, ch;
    int32_t x, y;
    int16_t buttons, wheel;
    uint32_t time_ms;        // uptime when it came
} px_wnd_ev_t;

typedef struct {
    uint64_t buf;            // px_wnd_ev_t[room]
    uint32_t room;
    uint32_t timeout_ms;     // 0: answer at once; -1 (0xFFFFFFFF): wait for one
} px_wnd_evbuf_t;

typedef struct {
    uint32_t w, h;           // the screen
    int32_t px, py;          // the pointer on the screen
    uint32_t desktop;        // 1 when a desktop shows windows now
    uint32_t pad;
} px_wnd_screen_t;

// For the desktop (SYS_DESK ops, pxdesk.h: only the program with the screen)
#define DESK_WLIST  14   // px_desk_text_t (buf, len): px_wnd_info_t of every window; the count
#define DESK_WMAP   15   // px_desk_text_t (pos: the id): maps its frames here, the address (same stride)
#define DESK_WUNMAP 16   // px_desk_text_t (pos: an address DESK_WMAP gave)
#define DESK_WEVENT 17   // px_desk_text_t (buf: px_wnd_ev_t*): to that window's program
#define DESK_WSHOWN 18   // px_desk_text_t (pos: id, len: the frame it shows now): counts it, wakes the program
#define DESK_RAWKEY 19   // px_desk_text_t (buf, len): the keyboard's raw scan codes (set 1) since the last call
#define DESK_WPTR   20   // px_desk_text_t (pos: x | y << 32): where the pointer is, for WND_SCREEN
#define DESK_W_WIN  8    // DESK_WAIT: a window came, changed, went or presented a frame

typedef struct {
    uint32_t id, pid;
    uint32_t w, h, stride, nbuf;
    uint32_t flags;          // WND_F_*
    uint32_t change;         // moves on when title, size, frames or shown change
    uint32_t frame;          // presents so far
    uint32_t front;          // the frame the last present named
    int32_t x, y;            // where the program asked for it
    int32_t dx, dy, dw, dh;  // what the presents since the last DESK_WLIST changed (dw == 0: nothing)
    char title[64];
    char prog[16];           // the program's name, from the kernel
} px_wnd_info_t;

#endif
