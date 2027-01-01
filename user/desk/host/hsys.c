// hsys.c - the desktop on the build machine (stage 70): a made-up kernel
// for testing the drawing without an emulator. A script (run.sh, demo.txt)
// gives the pointer, the keys and the time; "shot" saves the screen.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "desk.h"

long h_keys, h_ptr, h_scr;
px_desk_info_t si;
char tl[TLINES][160];
int tl_n, tl_ver;
static uint64_t vt;                      // the made-up clock, ms
static uint32_t* screen;
typedef struct { uint64_t t; char op[16]; int a, b; char s[64]; } ev_t;
static ev_t evs[4096];
static int nev, cur;
static int px = SW / 2, py = SH / 2, btn;
static char keyq[256]; static int kq;
static px_ptr_ev_t pq[64]; static int pqn;
static uint64_t unlock_at;

static void save(const char* name) {
    char p[256];
    snprintf(p, sizeof p, "%s/%s.ppm", getenv("OUT") ? getenv("OUT") : ".", name);
    FILE* f = fopen(p, "wb");
    fprintf(f, "P6\n%d %d\n255\n", SW, SH);
    for (int i = 0; i < SW * SH; i++) { uint32_t c = screen[i]; fputc((c >> 16) & 255, f); fputc((c >> 8) & 255, f); fputc(c & 255, f); }
    fclose(f);
}

#include "../../../abi/pxwnd.h"
// HOSTWIN=1: one program window (stage 73), a picture that changes each frame
static uint32_t* host_frame;
static uint32_t host_n;
static long host_win(long op, void* arg) {
    if (!getenv("HOSTWIN")) return 0;
    px_desk_text_t* t = arg;
    if (op == DESK_WLIST) {
        px_wnd_info_t* w = (px_wnd_info_t*)(uintptr_t)t->buf;
        memset(w, 0, sizeof *w);
        w->id = 65; w->pid = 9; w->w = 320; w->h = 280; w->stride = 320; w->nbuf = 1;
        w->flags = WND_F_SHOWN | WND_F_NOSIZE; w->change = 1; w->frame = ++host_n;
        w->x = 380; w->y = 190; w->dw = 320; w->dh = 280;
        strcpy(w->title, "GUI test"); strcpy(w->prog, "WGUI.EXE");
        if (host_frame) for (int y = 0; y < 280; y++) for (int x = 0; x < 320; x++)
            host_frame[y * 320 + x] = y >= 240 ? 0x202430 : ((x * 255 / 320) << 16) | (((y * 255 / 240) & 255) << 8) | 0x60;
        return 1;
    }
    if (op == DESK_WMAP) { if (!host_frame) host_frame = calloc(320 * 280, 4); return (long)(uintptr_t)host_frame; }
    return 0;
}

long sys_desk(long op, void* arg) {
    if (op >= DESK_WLIST && op <= DESK_WPTR) return host_win(op, arg);
    if (op == DESK_PRESENT) {
        px_desk_rect_t* q = arg;
        const uint32_t* b = (const uint32_t*)(uintptr_t)q->buf;
        for (int y = q->y; y < q->y + q->h; y++) memcpy(screen + (size_t)y * SW + q->x, b + (size_t)y * q->stride + q->x, (size_t)q->w * 4);
    }
    return 0;
}
int sys_init(void) {
    screen = calloc((size_t)SW * SH, 4);
    FILE* f = getenv("SCRIPT") ? fopen(getenv("SCRIPT"), "r") : NULL;
    if (!f) { fprintf(stderr, "desk: no script (SCRIPT=file)\n"); exit(2); }
    char line[256];
    uint64_t t = 0;
    while (f && fgets(line, sizeof line, f)) {
        ev_t e = { 0 };
        char op[16] = "";
        if (sscanf(line, "%15s", op) != 1 || op[0] == '#') continue;
        if (!strcmp(op, "wait")) { int ms; sscanf(line, "%*s %d", &ms); t += ms; continue; }
        e.t = t;
        strcpy(e.op, op);
        sscanf(line, "%*s %d %d", &e.a, &e.b);
        if (!strcmp(op, "shot") || !strcmp(op, "key") || !strcmp(op, "type")) sscanf(line, "%*s %63[^\n]", e.s);
        evs[nev++] = e;
    }
    if (f) fclose(f);
    si.cpus = 4; si.online = 4; si.load[0] = 12; si.load[1] = 5;
    si.mem_total = 512ull << 20; si.mem_free = 300ull << 20;
    si.disk_total = 512ull << 20;
    si.net_up = 1; si.ip = (10u << 24) | (0 << 16) | (2 << 8) | 15;
    si.users = getenv("NOUSERS") ? 0 : 1; si.locked = si.users; strcpy(si.names[0], "nenoxcz");
    si.stage = 70; si.procs = 3;
    const char* lines[] = { "Proxima kernel, stage 70", "root@proxima:/ $ ls", "APPS  EFI  HOME  SYSTEM", "root@proxima:/ $ " };
    for (int i = 0; i < 4; i++) { strcpy(tl[i], lines[i]); tl_n++; }
    return 0;
}
void sys_present(rect_t r) {
    r = rect_and(r, R(0, 0, SW, SH));
    for (int y = r.y; y < r.y + r.h; y++) memcpy(screen + (size_t)y * SW + r.x, fb + (size_t)y * SW + r.x, (size_t)r.w * 4);
}
void sys_info(void) {
    si.uptime_ms = vt;
    if (unlock_at && vt >= unlock_at) { si.locked = 0; strcpy(si.session, "nenoxcz"); unlock_at = 0; }
}
int sys_procs(px_desk_proc_t* out, int max) {
    const char* n[3] = { "desktop.elf", "shell", "netd" };
    int k = max < 3 ? max : 3;
    for (int i = 0; i < k; i++) { memset(&out[i], 0, sizeof out[i]); strcpy(out[i].name, n[i]); out[i].pid = i + 1; out[i].state = i ? 2 : 1; out[i].usage = i ? 0 : 7; }
    return k;
}
void sys_type(const char* s, int n) { if (memmem(s, (size_t)n, "login", 5)) unlock_at = vt + 300; }
// the next script events up to the time: shots are taken when the frame before is shown
int sys_wait(uint32_t ms) {
    uint64_t until = vt + ms;
    for (;;) {
        if (cur >= nev) return -9;   // the script is over
        ev_t* e = &evs[cur];
        if (e->t > until) { vt = until; return 0; }
        if (e->t > vt) vt = e->t;
        cur++;
        if (!strcmp(e->op, "shot")) { save(e->s); continue; }
        if (!strcmp(e->op, "end")) return -9;
        if (!strcmp(e->op, "move")) {
            int dx = e->a - px, dy = e->b - py;
            pq[pqn++] = (px_ptr_ev_t){ .dx = dx, .dy = -dy, .buttons = btn };
            px = e->a; py = e->b;
            return DESK_W_PTR;
        }
        if (!strcmp(e->op, "down") || !strcmp(e->op, "up")) {
            btn = e->op[0] == 'd';
            pq[pqn++] = (px_ptr_ev_t){ .dx = 0, .dy = 0, .buttons = btn };
            return DESK_W_PTR;
        }
        if (!strcmp(e->op, "type")) { for (char* p = e->s; *p && kq < 250; p++) keyq[kq++] = *p == '~' ? '\n' : *p; return DESK_W_KEYS; }
    }
}
int sys_keys(char* out, int max) { int n = kq < max ? kq : max; memcpy(out, keyq, (size_t)n); memmove(keyq, keyq + n, (size_t)(kq - n)); kq -= n; return n; }
int sys_ptr(px_ptr_ev_t* out, int max) { int n = pqn < max ? pqn : max; memcpy(out, pq, sizeof *out * (size_t)n); pqn = 0; return n; }
void sys_text_pull(void) {}
void sys_cur_line(char* out, int cap) { snprintf(out, (size_t)cap, "root@proxima:/ $ "); }
uint64_t now_ms(void) { return vt; }
void local_time(int* y, int* mo, int* d, int* wd, int* h, int* mi) { *y = 2026; *mo = 11; *d = 30; *wd = 3; *h = 9; *mi = 41 + (int)(vt / 60000); }
