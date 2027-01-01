// Glass Hop (stage 68): the kernel's side of the desktop (gui/desk.c)
#ifndef PROXIMA_DESK_H
#define PROXIMA_DESK_H
#include <stdint.h>
#include "../../abi/pxdesk.h"

void desk_line(const char* s);               // term_newline: a copy of each finished console line
int terminal_cur_line(char* out, int cap);   // gui/terminal.c: the line being written
void terminal_desk_seed(void);               // gui/terminal.c: the lines on the console now, to desk_line
px_desk_proc_t* desk_procs_buf(void);
uint64_t desk_text_pos(void);
uint32_t desk_text_take(char* out, uint32_t len, uint64_t* pos);
int desk_on(void);                           // the desktop has the screen
int desk_owner(void);                        // its pid, 0 when none
// Stage 73 (Window Hop, sched/wnd.c): programs' windows
struct regs;
struct process;
long sys_wnd(struct regs* r);                          // SYS_WND
long wnd_desk(struct process* g, uint32_t op, uint64_t ut);   // DESK_WLIST .. DESK_WPTR
uint32_t wnd_pending(struct process* me);              // DESK_WAIT: DESK_W_WIN
void wnd_raw_key(uint8_t sc);                          // the keyboard's raw scan codes
void wnd_process_gone(struct process* p);
long desk_take(int pid);
long desk_type(const char* s, uint32_t n);
void desk_serve(void);                       // core 0: the keys it typed
int desk_compose_check(void);                // graphics_compose: 1 = draw nothing
int desk_attention(int had);                 // F12
void desk_info(px_desk_info_t* d);
void users_desk_info(px_desk_info_t* d);     // sched/users.c
// Copies of older functions for the new code (a new caller would change how
// LTO builds the old callers): sched.c, net.c, fat32.c, pmm.c
int sched_alive_late(int pid);
int sched_desk_procs(px_desk_proc_t* out, int max);
int fat32_up_late(void);
void fat32_space_late(uint64_t* free_bytes, uint64_t* total_bytes);

#endif
