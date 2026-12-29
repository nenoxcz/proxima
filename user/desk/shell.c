// shell.c - the desktop itself: lock screen, menu bar, dock, windows,
// Control Center, Launchpad, Search, notifications, the cursor, and the
// main loop. Sizes, colors and words follow the design (styles.css,
// desktop.jsx, overlays.jsx); where Proxima has no such thing yet (sound,
// a battery, the AI apps) the design's control is left out or says so.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "desk.h"
#include "../proxima.h"

float text_tnum(int f, float size, float x, float y, col_t c, const char* s, float ls);
float text_tnum_w(int f, float size, const char* s, float ls);
float font_line(int f, float size);

prefs_t P = { 0, 0, 0, 0, 0, 0, 100, 0, 540 };
theme_t T;
int mouse_x = SW / 2, mouse_y = SH / 2;

// --- Theme (styles.css) -------------------------------------------------------
void theme_apply(void) {
    if (P.theme == 0) {
        T = (theme_t){ HEX(0x2997ff), RGBA(41, 151, 255, 46), HEX(0xf3f3f5), HEX(0xa0a0a8), HEX(0x6c6c76),
                       HEX(0x1c1c20), HEX(0x2a2a2f), HEX(0x34343a), RGBA(255, 255, 255, 31), RGBA(255, 255, 255, 18),
                       RGBA(38, 38, 44, 140), RGBA(34, 34, 40, 199), RGBA(255, 255, 255, 31), RGBA(30, 30, 35, 209),
                       RGBA(40, 40, 46, 153), RGBA(255, 255, 255, 26), RGBA(20, 20, 24, 140), HEX(0xf3f3f5),
                       RGBA(40, 40, 46, 102), RGBA(255, 255, 255, 36), RGBA(255, 255, 255, 41) };
        if (P.tone == 1) { T.glass_bg = RGBA(28, 36, 50, 153); T.dock_bg = RGBA(30, 40, 56, 122); }
        if (P.tone == 2) { T.glass_bg = RGBA(34, 34, 40, 240); T.window_bg = RGBA(28, 28, 33, 250); T.dock_bg = RGBA(40, 40, 46, 209); T.menubar_bg = RGBA(20, 20, 24, 217); }
    } else {
        T = (theme_t){ HEX(0x0066cc), RGBA(0, 102, 204, 31), HEX(0x1d1d1f), HEX(0x6b6b70), HEX(0x9a9aa0),
                       HEX(0xffffff), HEX(0xf5f5f7), HEX(0xececef), RGBA(0, 0, 0, 26), RGBA(0, 0, 0, 15),
                       RGBA(255, 255, 255, 158), RGBA(255, 255, 255, 199), RGBA(255, 255, 255, 140), RGBA(250, 250, 252, 219),
                       RGBA(246, 246, 249, 179), RGBA(0, 0, 0, 31), RGBA(255, 255, 255, 128), HEX(0x1d1d1f),
                       RGBA(255, 255, 255, 107), RGBA(255, 255, 255, 153), RGBA(0, 0, 0, 31) };
        if (P.tone == 1) { T.glass_bg = RGBA(238, 244, 252, 153); T.dock_bg = RGBA(232, 240, 251, 117); }
        if (P.tone == 2) { T.glass_bg = RGBA(255, 255, 255, 235); T.window_bg = RGBA(252, 252, 253, 250); T.dock_bg = RGBA(255, 255, 255, 204); T.menubar_bg = RGBA(255, 255, 255, 217); }
    }
}

// --- Settings, kept on the disk --------------------------------------------------
static const char* PREF_PATHS[] = { "/APPS/PROXIMA.DESKTOP/DESK.CFG", "/DESK.CFG" };
void prefs_load(void) {
    for (int i = 0; i < 2; i++) {
        FILE* f = fopen(PREF_PATHS[i], "rb");
        if (!f) continue;
        prefs_t p;
        if (fread(&p, 1, sizeof p, f) == sizeof p && p.bright >= 20 && p.bright <= 100) P = p;
        fclose(f);
        return;
    }
}
void prefs_save(void) {
    for (int i = 0; i < 2; i++) {
        FILE* f = fopen(PREF_PATHS[i], "wb");
        if (!f) continue;
        fwrite(&P, 1, sizeof P, f);
        fclose(f);
        return;
    }
}

// --- Damage ---------------------------------------------------------------------
static rect_t dirty;
void damage(rect_t r) { dirty = rect_or(dirty, rect_and(r, R(0, 0, SW, SH))); }
void damage_all(void) { dirty = R(0, 0, SW, SH); }

// --- State ----------------------------------------------------------------------
#define MAXWIN 12
static win_t wins[MAXWIN];
static int nwin, ztop = 20, next_id = 1;
static int locked = 1;
static char pw[64];
static int pwn, lock_who, lock_wait, lock_bad;
static uint64_t lock_sent;
enum { OV_NONE, OV_SPOT, OV_LAUNCH, OV_CONTROL, OV_NOTIF };
static int overlay;
static char query[64];
static int queryn;
static int menu_open = -1;          // which menu bar menu
static int menu_x;
static int drag = 0, drag_win = -1, drag_dx, drag_dy, drag_w0, drag_h0, drag_mx, drag_my;
static int slider_drag;
static int hover_dock = -1, hover_menu = -1;
static int buttons;
float cpu_hist_pub[40];
#define cpu_hist cpu_hist_pub
static char clock_s[16], date_short[32], date_long[48];
static int last_min = -1;

typedef struct { int app; char title[48]; char body[96]; uint64_t at; } note_t;
static note_t notes[12];
static int nnotes;
static int toast = -1;
static uint64_t toast_until;

void notify(int app, const char* title, const char* body) {
    memmove(&notes[1], &notes[0], sizeof notes[0] * 11);
    notes[0].app = app;
    snprintf(notes[0].title, sizeof notes[0].title, "%s", title);
    snprintf(notes[0].body, sizeof notes[0].body, "%s", body);
    notes[0].at = now_ms();
    if (nnotes < 12) nnotes++;
    if (!P.focus && !locked) { toast = 0; toast_until = now_ms() + 4200; damage(R(SW - 340, 36, 340, 90)); }
}

// --- Windows -------------------------------------------------------------------------
static int dock_foot(void) { return P.dock == 2 ? 40 : P.dock == 1 ? 112 : 124; }
static int dock_rail(void) { return P.dock == 2 ? 88 : 6; }

static rect_t win_rect(win_t* w) {
    if (w->max) return R(dock_rail(), 34, SW - dock_rail() - 6, SH - dock_foot());
    return R(w->x, w->y, w->w, w->h);
}
rect_t win_body(win_t* w) {
    rect_t r = win_rect(w);
    int tb = P.chrome ? 40 : 42;
    return R(r.x, r.y + tb, r.w, r.h - tb);
}
static rect_t win_bounds(win_t* w) {     // with the shadow
    rect_t r = win_rect(w);
    return R(r.x - 70, r.y - 50, r.w + 140, r.h + 150);
}

static win_t* front(void) {
    win_t* f = NULL;
    for (int i = 0; i < nwin; i++) if (!wins[i].min && (!f || wins[i].z > f->z)) f = &wins[i];
    return f;
}

static void raise_win(win_t* w) {
    if (w->z == ztop) return;
    w->z = ++ztop;
    damage(win_bounds(w));
    damage(R(0, 0, SW, 30));
}

void open_app(int app) {
    for (int i = 0; i < nwin; i++)
        if (wins[i].app == app) { wins[i].min = 0; raise_win(&wins[i]); damage(win_bounds(&wins[i])); overlay = OV_NONE; damage_all(); return; }
    if (nwin == MAXWIN) return;
    win_t* w = &wins[nwin];
    memset(w, 0, sizeof *w);
    int n = nwin % 5;
    w->app = app;
    w->id = next_id++;
    w->w = APPS[app].w < SW - 24 ? APPS[app].w : SW - 24;
    w->h = APPS[app].h < SH - 30 - 16 - 92 ? APPS[app].h : SH - 30 - 16 - 92;
    w->x = 80 + n * 38 + (P.dock == 2 ? 30 : 0);
    if (w->x > SW - w->w - 12) w->x = SW - w->w - 12;
    w->y = 70 + n * 30;
    if (w->y > SH - w->h - 92) w->y = SH - w->h - 92;
    if (w->y < 38) w->y = 38;
    w->z = ++ztop;
    nwin++;
    if (app == A_FINDER) strcpy(w->path, "/");
    overlay = OV_NONE;
    damage_all();
}

static void close_win(int i) {
    app_close(&wins[i]);
    damage(win_bounds(&wins[i]));
    memmove(&wins[i], &wins[i + 1], sizeof wins[0] * (size_t)(nwin - i - 1));
    nwin--;
    damage(R(0, 0, SW, 30));
    damage(R(0, SH - 100, SW, 100));
}

// --- Small parts ---------------------------------------------------------------------
void toggle(float x, float y, int on) {
    fill_rrect(x, y, 40, 24, 12, on ? T.accent : T.track);
    float kx = on ? x + 18 : x + 2;
    shadow(kx, y + 2, 20, 20, 10, 1, 3, 0, RGBA(0, 0, 0, 77));
    fill_circle(kx + 10, y + 12, 10, HEX(0xFFFFFF));
}

void seg(float x, float y, const char** opts, int n, int on, rect_t* hit) {
    float w[8], total = 4;
    for (int i = 0; i < n; i++) { w[i] = text_w(F_MED, 13, opts[i]) + 24; total += w[i] + (i ? 2 : 0); }
    fill_rrect(x, y, total, 30, 9, T.surface2);
    float cx = x + 2;
    for (int i = 0; i < n; i++) {
        if (i == on) {
            shadow(cx, y + 2, w[i], 26, 7, 1, 2, 0, RGBA(0, 0, 0, 26));
            fill_rrect(cx, y + 2, w[i], 26, 7, T.surface);
        }
        text(F_MED, 13, cx + 12, y + 7, i == on ? T.text : T.muted, opts[i]);
        if (hit) hit[i] = R((int)cx, (int)y, (int)w[i], 30);
        cx += w[i] + 2;
    }
}

void button_soft(float x, float y, const char* label, rect_t* hit) {
    float w = text_w(F_MED, 13, label) + 32;
    fill_rrect(x, y, w, 30, 15, T.surface2);
    text(F_MED, 13, x + 16, y + 7, T.text, label);
    if (hit) *hit = R((int)x, (int)y, (int)w, 30);
}

void button_primary(float x, float y, float h, const char* label, const char* ic, rect_t* hit, float alpha) {
    float tw = text_w(F_MED, 14, label), w = tw + 32 + (ic ? 22 : 0);
    fill_rrect(x, y, w, h, h / 2, with_alpha(T.accent, alpha));
    float tx = x + 16;
    if (ic) { icon(ic, tx, y + (h - 15) / 2, 15, 2, with_alpha(HEX(0xFFFFFF), alpha)); tx += 22; }
    text(F_MED, 14, tx, y + (h - 17) / 2, with_alpha(HEX(0xFFFFFF), alpha), label);
    if (hit) *hit = R((int)x, (int)y, (int)w, (int)h);
}

void blank_state(rect_t r, const char* t, const char* d) {
    float cy = r.y + r.h * 0.38f;
    text_c(F_SEMI, 22, r.x + r.w / 2.f, cy, T.text, t);
    char lines[4][128];
    int n = text_wrap(F_REG, 14, d, r.w - 80, lines, 4);
    for (int i = 0; i < n; i++) text_c(F_REG, 14, r.x + r.w / 2.f, cy + 36 + i * 20, T.muted, lines[i]);
}

// --- Clock -------------------------------------------------------------------------------
static const char* WD[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char* MO[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
static int clock_tick(void) {
    int y, mo, d, wd, h, mi;
    local_time(&y, &mo, &d, &wd, &h, &mi);
    if (mi == last_min) return 0;
    last_min = mi;
    snprintf(clock_s, sizeof clock_s, "%d:%02d %s", h % 12 ? h % 12 : 12, mi, h < 12 ? "AM" : "PM");
    snprintf(date_short, sizeof date_short, "%.3s, %.3s %d", WD[wd], MO[mo], d);
    snprintf(date_long, sizeof date_long, "%s, %s %d", WD[wd], MO[mo], d);
    return 1;
}

static int cpu_now(void) {
    unsigned s = 0, n = 0;
    for (unsigned i = 0; i < si.cpus && i < DESK_MAX_CPU; i++) if (si.load[i] || i < si.online) { s += si.load[i]; n++; }
    return n ? (int)(s / n) : 0;
}

// --- Menu bar ----------------------------------------------------------------------------
typedef struct { const char* label; const char* key; int on, off, act; } mi_t;
enum { M_APP, M_FILE, M_EDIT, M_VIEW, M_GO, M_WINDOW, M_HELP };
static const char* MENU_NAMES[] = { "App", "File", "Edit", "View", "Go", "Window", "Help" };
static rect_t mb_hit[8];
static int mb_kind[8], mb_n;
static rect_t mbr_cpu, mbr_ctl, mbr_search, mbr_wifi, mbr_clock, mbr_logo;

static int menu_items(int k, mi_t* m) {
    win_t* f = front();
    int n = 0;
    #define ITEM(l, kk, o, of, a) m[n++] = (mi_t){ l, kk, o, of, a }
    #define LINE() m[n++] = (mi_t){ "-", NULL, 0, 0, 0 }
    switch (k) {
    case M_APP:
        if (f) { ITEM("Hide", NULL, 0, 0, 1); ITEM("Quit", NULL, 0, 0, 2); }
        else { ITEM("Settings\xE2\x80\xA6", NULL, 0, 0, 3); LINE(); ITEM("Lock screen", NULL, 0, 0, 4); }
        break;
    case M_FILE: ITEM("Open File Explorer", NULL, 0, 0, 10); ITEM("Open Terminal", NULL, 0, 0, 11); LINE(); ITEM("Close window", NULL, 0, !f, 12); break;
    case M_EDIT: ITEM("Undo", NULL, 0, 1, 0); ITEM("Redo", NULL, 0, 1, 0); LINE(); ITEM("Cut", NULL, 0, 1, 0); ITEM("Copy", NULL, 0, 1, 0); ITEM("Select all", NULL, 0, 1, 0); break;
    case M_VIEW:
        ITEM(P.theme == 0 ? "Light theme" : "Dark theme", NULL, 0, 0, 20);
        ITEM("Reduce transparency", NULL, P.tone == 2, 0, 21); LINE();
        ITEM("Dock as dock", NULL, P.dock == 0, 0, 22); ITEM("Dock as bar", NULL, P.dock == 1, 0, 23); ITEM("Dock as rail", NULL, P.dock == 2, 0, 24);
        break;
    case M_GO: ITEM("Disk", NULL, 0, 0, 30); ITEM("Apps", NULL, 0, 0, 31); ITEM("Homes", NULL, 0, 0, 32); ITEM("Boot (EFI)", NULL, 0, 0, 33); break;
    case M_WINDOW:
        ITEM("Minimize", NULL, 0, !f, 40); ITEM(f && f->max ? "Restore" : "Fill screen", NULL, 0, !f, 41);
        ITEM("Left half", NULL, 0, !f, 42); ITEM("Right half", NULL, 0, !f, 43);
        if (nwin) LINE();
        for (int i = 0; i < nwin && n < 15; i++) ITEM(APPS[wins[i].app].label, NULL, f == &wins[i], 0, 100 + i);
        break;
    case M_HELP: ITEM("Search", NULL, 0, 0, 50); ITEM("Lock screen", NULL, 0, 0, 4); ITEM("Ask LOGOS\xE2\x80\xA6", NULL, 0, 0, 51); break;
    }
    return n;
}

static void lock_now(void);
static void go_place(const char* path) {
    open_app(A_FINDER);
    for (int i = 0; i < nwin; i++) if (wins[i].app == A_FINDER) { snprintf(wins[i].path, sizeof wins[i].path, "%s", path); wins[i].pick[0] = 0; wins[i].look = 0; wins[i].scroll = 0; }
    damage_all();
}

static void menu_act(int a) {
    win_t* f = front();
    int fi = f ? (int)(f - wins) : -1;
    if (a == 1 && f) { f->min = 1; damage_all(); }
    else if (a == 2 && f) close_win(fi);
    else if (a == 3) open_app(A_SETTINGS);
    else if (a == 4) lock_now();
    else if (a == 10) open_app(A_FINDER);
    else if (a == 11) open_app(A_TERMINAL);
    else if (a == 12 && f) close_win(fi);
    else if (a == 20) { P.theme = !P.theme; theme_apply(); if (P.wall) wall_build(); prefs_save(); damage_all(); }
    else if (a == 21) { P.tone = P.tone == 2 ? 0 : 2; theme_apply(); wall_build(); prefs_save(); damage_all(); }
    else if (a >= 22 && a <= 24) { P.dock = a - 22; prefs_save(); damage_all(); }
    else if (a == 30) go_place("/");
    else if (a == 31) go_place("/APPS");
    else if (a == 32) go_place("/HOME");
    else if (a == 33) go_place("/EFI");
    else if (a == 40 && f) { f->min = 1; damage_all(); }
    else if (a == 41 && f) { f->max = !f->max; damage_all(); }
    else if ((a == 42 || a == 43) && f) {
        int l = dock_rail(), w = (SW - l - 12) / 2;
        f->max = 0; f->x = l + (a - 42) * (w + 6); f->y = 34; f->w = w; f->h = SH - dock_foot();
        damage_all();
    }
    else if (a == 50) { overlay = OV_SPOT; queryn = 0; query[0] = 0; damage_all(); }
    else if (a == 51) open_app(A_LOGOS);
    else if (a >= 100 && a - 100 < nwin) open_app(wins[a - 100].app);
}

static void draw_menubar(void) {
    rect_t bar = R(0, 0, SW, 30);
    if (rect_empty(rect_and(bar, clip))) return;
    glass_rrect(0, 0, SW, 30, 0, T.menubar_bg);
    line_h(0, 29, SW, with_alpha(T.hairline_soft, 0.6f));
    col_t tc = T.menubar_text;
    float x = 12;
    // ◐: the logo, drawn (the design uses the character U+25D0)
    float lw = 32;
    mbr_logo = R((int)x, 3, (int)lw, 24);
    if (hover_menu == 99) fill_rrect(x, 3, lw, 24, 6, T.accent_soft);
    stroke_circle(x + lw / 2, 15, 6, 1.6f, tc);
    plutovg_canvas_new_path(cv);
    plutovg_canvas_move_to(cv, x + lw / 2, 9);
    plutovg_canvas_arc_to(cv, 6, 6, 0, 0, 0, x + lw / 2, 21);
    plutovg_canvas_close_path(cv);
    plutovg_canvas_set_rgba(cv, ((tc >> 16) & 255) / 255.f, ((tc >> 8) & 255) / 255.f, (tc & 255) / 255.f, 1);
    plutovg_canvas_fill(cv);
    x += lw + 2;
    win_t* f = front();
    mb_n = 0;
    int list[6] = { M_APP, M_FILE, M_EDIT, M_VIEW, f ? M_WINDOW : M_GO, M_HELP };
    for (int i = 0; i < 6; i++) {
        const char* label = i == 0 ? (f ? APPS[f->app].label : "Desktop") : MENU_NAMES[list[i]];
        int strong = i == 0;
        float w = text_w(strong ? F_SEMI : F_REG, 13, label) + 18;
        if (menu_open == list[i] || hover_menu == i) fill_rrect(x, 4, w, 22, 6, T.accent_soft);
        text_ls(strong ? F_SEMI : F_REG, 13, x + 9, 7, tc, label, -0.1f);
        mb_hit[mb_n] = R((int)x, 0, (int)w, 30);
        mb_kind[mb_n++] = list[i];
        x += w + 2;
    }
    // right side: the CPU, Control Center, Search, the network, the date and time
    float rx = SW - 12;
    char ds[64];
    snprintf(ds, sizeof ds, "%s   %s", date_short, clock_s);
    float cw = text_tnum_w(F_REG, 13, ds, -0.1f) + 16;
    rx -= cw;
    mbr_clock = R((int)rx, 3, (int)cw, 24);
    text_tnum(F_REG, 13, rx + 8, 7, tc, ds, -0.1f);
    rx -= 2 + 31;
    mbr_wifi = R((int)rx, 3, 31, 24);
    icon(si.net_up ? "wifi" : "wifi", rx + 8, 7.5f, 15, 2, with_alpha(tc, si.net_up ? 1.0f : 0.4f));
    rx -= 2 + 31;
    mbr_search = R((int)rx, 3, 31, 24);
    icon("search", rx + 8, 7.5f, 15, 2, tc);
    rx -= 2 + 32;
    mbr_ctl = R((int)rx, 3, 32, 24);
    icon("control", rx + 8, 7, 16, 2, tc);
    char pct[8];
    snprintf(pct, sizeof pct, "%d%%", cpu_now());
    float pw2 = text_tnum_w(F_REG, 12, pct, 0) + 15 + 6 + 16;
    rx -= 2 + pw2;
    mbr_cpu = R((int)rx, 3, (int)pw2, 24);
    icon("cpu", rx + 8, 7.5f, 15, 2, HEX(0x34d27b));
    text_tnum(F_REG, 12, rx + 8 + 15 + 6, 8, tc, pct, 0);
}

static rect_t menu_rect(int k) {
    mi_t m[20];
    int n = menu_items(k, m), h = 10;
    for (int i = 0; i < n; i++) h += m[i].label[0] == '-' ? 11 : 27;
    int x = menu_x;
    if (x > SW - 218) x = SW - 218;
    if (x < 6) x = 6;
    return R(x, 34, 210, h);
}

static int menu_hover = -1;
static void draw_menu(void) {
    if (menu_open < 0) return;
    rect_t r = menu_rect(menu_open);
    shadow(r.x, r.y, r.w, r.h, 11, 24, 60, -16, RGBA(0, 0, 0, P.theme ? 89 : 153));
    glass_rrect(r.x, r.y, r.w, r.h, 11, T.glass_strong);
    hairline_rrect(r.x, r.y, r.w, r.h, 11, T.glass_border);
    mi_t m[20];
    int n = menu_items(menu_open, m);
    float y = r.y + 5;
    for (int i = 0; i < n; i++) {
        if (m[i].label[0] == '-') { line_h(r.x + 9, (int)y + 5, r.w - 18, T.hairline_soft); y += 11; continue; }
        int hov = menu_hover == i && !m[i].off;
        if (hov) fill_rrect(r.x + 5, y, r.w - 10, 27, 7, T.accent);
        col_t c = hov ? HEX(0xFFFFFF) : with_alpha(T.text, m[i].off ? 0.35f : 1);
        if (m[i].on) icon("check", r.x + 5 + 4 + 2, y + 7, 13, 2.6f, c);
        text(F_REG, 13, r.x + 5 + 4 + 18 + 4, y + 6, c, m[i].label);
        y += 27;
    }
}

static int menu_hit(int x, int y) {
    rect_t r = menu_rect(menu_open);
    if (!in_rect(r, x, y)) return -2;
    mi_t m[20];
    int n = menu_items(menu_open, m);
    float yy = r.y + 5;
    for (int i = 0; i < n; i++) {
        float h = m[i].label[0] == '-' ? 11 : 27;
        if (y >= yy && y < yy + h) return m[i].label[0] == '-' || m[i].off ? -1 : i;
        yy += h;
    }
    return -1;
}

// --- Dock ------------------------------------------------------------------------------------
static const int DOCK_ORDER[] = { A_LAUNCHER, A_FINDER, A_BROWSER, A_LOGOS, A_STUDIO, A_MODELS, A_MONITOR, A_TERMINAL, A_SETTINGS };
static int dock_items(int* out) {
    int n = 0;
    for (int i = 0; i < 9; i++) out[n++] = DOCK_ORDER[i];
    for (int i = 0; i < nwin; i++) {           // anything else sits here only while it runs
        int k = wins[i].app, there = 0;
        for (int j = 0; j < n; j++) if (out[j] == k) there = 1;
        if (!there) out[n++] = k;
    }
    return n;
}
static int running(int app) { for (int i = 0; i < nwin; i++) if (wins[i].app == app) return 1; return 0; }

static rect_t dock_rect(void) {
    int it[12], n = dock_items(it);
    if (P.dock == 1) return R(0, SH - 62, SW, 62);
    int len = 10 + n * 50 + (n - 1 + 2) * 8 + 1 + 4 + 50 + 10;
    if (P.dock == 2) return R(10, 30 + (SH - 30 - len) / 2, 70, len);
    return R((SW - len) / 2, SH - 10 - 70, len, 70);
}
static rect_t dock_slot(int i, int n) {   // i == n: Launchpad
    rect_t d = dock_rect();
    int step = 58, extra = i == n ? 8 + 1 + 4 + 8 : 0;
    if (P.dock == 1) {
        int len = n * 50 + (n + 1) * 6 + 1 + 4 + 50, x0 = (SW - len) / 2;
        return R(x0 + i * 56 + (i == n ? 6 + 1 + 4 + 6 : 0), d.y + 6, 50, 50);
    }
    if (P.dock == 2) return R(d.x + 10, d.y + 10 + i * step + extra, 50, 50);
    return R(d.x + 10 + i * step + extra, d.y + 8, 50, 50);
}

static void draw_dock(void) {
    rect_t d = dock_rect();
    if (rect_empty(rect_and(R(d.x - 60, d.y - 60, d.w + 120, d.h + 120), clip))) return;
    int it[12], n = dock_items(it);
    float r = P.dock == 1 ? 0 : 22;
    shadow(d.x, d.y, d.w, d.h, r, 16, 50, -10, RGBA(0, 0, 0, P.theme ? 71 : 140));
    glass_rrect(d.x, d.y, d.w, d.h, r, T.dock_bg);
    hairline_rrect(d.x, d.y, d.w, d.h, r, T.dock_border);
    for (int i = 0; i <= n; i++) {
        rect_t s = dock_slot(i, n);
        float lift = hover_dock == i ? (P.dock == 2 ? 0 : -8) : 0, lx = hover_dock == i && P.dock == 2 ? 8 : 0;
        float sz = hover_dock == i ? 53 : 50, off = (sz - 50) / 2;
        if (i < n) app_icon(it[i], s.x + lx - off, s.y + lift - off, sz, -1);
        else {
            float rr = sz * (P.icons == 0 ? 0.24f : P.icons == 1 ? 0.14f : 0.5f);
            grad_rrect(s.x + lx - off, s.y + lift - off, sz, sz, rr, HEX(0x8a8f99), HEX(0x5a606a), 160);
            icon("grid", s.x + lx - off + (sz - 26) / 2, s.y + lift - off + (sz - 26) / 2, 26, 2, HEX(0xFFFFFF));
        }
        if (i < n && running(it[i])) {
            if (P.dock == 2) fill_circle(s.x - 5, s.y + 25, 2, with_alpha(T.muted, 0.9f));
            else fill_circle(s.x + 25, s.y + 50 + 3 + 2, 2, with_alpha(T.muted, 0.9f));
        }
        if (i == n - 1) {   // the divider before Launchpad
            if (P.dock == 2) line_h(s.x + 3, s.y + 50 + 8 + 2, 44, T.hairline);
            else line_v(s.x + 50 + 8 + 2, s.y + 3, 44, T.hairline);
        }
    }
    // the tip over the item under the pointer
    if (hover_dock >= 0 && hover_dock <= n) {
        const char* label = hover_dock < n ? APPS[it[hover_dock]].label : "Launchpad";
        rect_t s = dock_slot(hover_dock, n);
        float w = text_w(F_REG, 12, label) + 20, h = 24;
        float tx = s.x + 25 - w / 2, ty = s.y - 8 - 12 - h;
        if (P.dock == 2) { tx = s.x + 58 + 12; ty = s.y + 25 - h / 2; }
        shadow(tx, ty, w, h, 8, 24, 60, -16, RGBA(0, 0, 0, 120));
        glass_rrect(tx, ty, w, h, 8, T.glass_strong);
        hairline_rrect(tx, ty, w, h, 8, T.glass_border);
        text_ls(F_REG, 12, tx + 10, ty + 5, T.text, label, -0.1f);
    }
}
static rect_t dock_damage(void) { rect_t d = dock_rect(); return R(d.x - 80, d.y - 70, d.w + 160, d.h + 110); }

// --- Window drawing ------------------------------------------------------------------------------
static rect_t tl_hit[3];
static void draw_window(win_t* w, int focused) {
    rect_t r = win_rect(w);
    if (rect_empty(rect_and(win_bounds(w), clip))) return;
    if (focused) {
        shadow(r.x, r.y, r.w, r.h, 14, 30, 90, -20, RGBA(0, 0, 0, P.theme ? 102 : 179));
        shadow(r.x, r.y, r.w, r.h, 14, 8, 24, -8, RGBA(0, 0, 0, P.theme ? 56 : 128));
    } else {
        shadow(r.x, r.y, r.w, r.h, 14, 20, 50, -16, RGBA(0, 0, 0, 89));
    }
    glass_rrect(r.x, r.y, r.w, r.h, 14, T.window_bg);
    clip_push(r);
    int tb = P.chrome ? 40 : 42;
    // the title bar
    plutovg_canvas_save(cv);
    plutovg_canvas_new_path(cv);
    plutovg_canvas_round_rect(cv, r.x, r.y, r.w, r.h, 14, 14);
    plutovg_canvas_clip(cv);
    fill_rect(R(r.x, r.y, r.w, tb), with_alpha(T.titlebar, focused ? 1 : 0.85f));
    line_h(r.x, r.y + tb - 1, r.w, with_alpha(T.hairline_soft, 0.6f));
    // the app's body (clipped to the rounded window)
    rect_t body = R(r.x, r.y + tb, r.w, r.h - tb);
    clip_push(body);
    app_draw(w, body, focused);
    clip_pop();
    plutovg_canvas_restore(cv);
    // inset 0 1px 0: the light top edge
    float a = focused ? 1 : 0.85f;
    if (!P.chrome) {
        col_t tlc[3] = { HEX(0xff5f57), HEX(0xfebc2e), HEX(0x28c840) };
        int over = in_rect(R(r.x + 14, r.y + 15, 52, 12), mouse_x, mouse_y);
        const char* glyph[3] = { "tl-close", "tl-min", "tl-max" };
        for (int i = 0; i < 3; i++) {
            float cx = r.x + 14 + 6 + i * 20, cy = r.y + tb / 2.f;
            fill_circle(cx, cy, 6, focused || over ? tlc[i] : with_alpha(T.muted, 0.45f));
            if (over) icon(glyph[i], cx - 4, cy - 4, 8, 2.4f, RGBA(0, 0, 0, 128));
            tl_hit[i] = R((int)cx - 7, (int)cy - 7, 14, 14);
        }
        text_ls(F_SEMI, 13, r.x + 14 + 52 + 10, r.y + tb / 2.f - 8, with_alpha(T.text, a), APPS[w->app].label, -0.2f);
    } else {
        text_ls(F_SEMI, 13, r.x + 14 + 4, r.y + tb / 2.f - 8, with_alpha(T.text, a), APPS[w->app].label, -0.2f);
        const char* g[3] = { "win-min", w->max ? "win-restore" : "win-max", "x" };
        for (int i = 0; i < 3; i++) {
            rect_t b = R(r.x + r.w - 46 * (3 - i), r.y, 46, 40);
            if (in_rect(b, mouse_x, mouse_y)) fill_rect(b, i == 2 ? HEX(0xe81123) : T.hairline_soft);
            icon(g[i], b.x + 17, b.y + 14, 12, 2, in_rect(b, mouse_x, mouse_y) && i == 2 ? HEX(0xFFFFFF) : T.muted);
        }
    }
    clip_pop();
    hairline_rrect(r.x, r.y, r.w, r.h, 14, T.window_border);
    clip_push(R(r.x, r.y, r.w, 2));
    stroke_rrect(r.x + 0.5f, r.y + 1, r.w - 1, r.h - 1.5f, 14, 1, RGBA(255, 255, 255, P.theme ? 153 : 20));
    clip_pop();
}

// which traffic light / Windows button is at x, y (0 close, 1 min, 2 max)
static int chrome_hit(win_t* w, int x, int y) {
    rect_t r = win_rect(w);
    if (!P.chrome) {
        for (int i = 0; i < 3; i++) {
            float cx = r.x + 14 + 6 + i * 20, cy = r.y + 21;
            if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= 64) return i;
        }
        return -1;
    }
    for (int i = 0; i < 3; i++) if (in_rect(R(r.x + r.w - 46 * (3 - i), r.y, 46, 40), x, y)) return i == 0 ? 1 : i == 1 ? 2 : 0;
    return -1;
}

// --- Overlays -----------------------------------------------------------------------------
static int spot_results(int* out) {
    int n = 0;
    char q[64];
    for (int i = 0; i <= queryn; i++) q[i] = (char)((query[i] >= 'A' && query[i] <= 'Z') ? query[i] + 32 : query[i]);
    for (int k = 0; k < A_COUNT; k++) {
        if (k == A_ASCII) continue;
        char l[64];
        snprintf(l, sizeof l, "%s", APPS[k].label);
        for (char* p = l; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
        if (!queryn ? n < 6 : strstr(l, q) != NULL) out[n++] = k;
    }
    return n;
}

static void draw_spotlight(void) {
    int res[12], n = spot_results(res);
    float w = 580, x = (SW - w) / 2, y = SH * 0.16f, h = 62 + (n ? 17 + n * 46 : 0);
    shadow(x, y, w, h, 18, 24, 60, -16, RGBA(0, 0, 0, P.theme ? 89 : 153));
    glass_rrect(x, y, w, h, 18, T.glass_bg);
    hairline_rrect(x, y, w, h, 18, T.glass_border);
    icon("search", x + 20, y + 20, 22, 2, T.muted);
    if (queryn) {
        float tw = text_ls(F_REG, 22, x + 54, y + 17, T.text, query, -0.4f);
        fill_rect(R((int)(x + 56 + tw), (int)y + 19, 2, 26), T.accent);
    } else {
        fill_rect(R((int)x + 54, (int)y + 19, 2, 26), T.accent);
        text_ls(F_REG, 22, x + 58, y + 17, T.muted, "PROXIMA Search", -0.4f);
    }
    if (!n) return;
    line_h((int)x, (int)(y + 62), (int)w, T.hairline_soft);
    for (int i = 0; i < n; i++) {
        float iy = y + 62 + 8 + i * 46;
        if (i == 0) fill_rrect(x + 8, iy, w - 16, 44, 10, T.accent);
        col_t c = i == 0 ? HEX(0xFFFFFF) : T.text;
        float ix = x + 8 + 12;
        grad_rrect(ix, iy + 7, 30, 30, 8, APPS[res[i]].g0, APPS[res[i]].g1, 160);
        app_glyph(APPS[res[i]].glyph, ix, iy + 7, 30);
        text(F_MED, 15, ix + 30 + 13, iy + 12, c, APPS[res[i]].label);
        text_r(F_REG, 12, x + w - 8 - 12, iy + 15, with_alpha(c, 0.6f), "Application");
    }
}

static void draw_launcher(void) {
    // the whole screen behind: blurred (40px), tinted with the accent
    blit_surface(wall_glass, 0, 0);
    fill_rect(R(0, 0, SW, SH), T.accent_soft);
    float sw = 220 + 36 + 17, sx = (SW - sw) / 2, sy = 70;
    fill_rrect(sx, sy, sw, 38, 19, T.glass_strong);
    hairline_rrect(sx, sy, sw, 38, 19, T.glass_border);
    icon("search", sx + 18, sy + 10.5f, 17, 2, T.muted);
    if (queryn) text(F_REG, 15, sx + 18 + 27, sy + 10, T.text, query);
    else text(F_REG, 15, sx + 18 + 27, sy + 10, T.muted, "Search apps");
    int items[12], n = 0;
    char q[64];
    for (int i = 0; i <= queryn; i++) q[i] = (char)((query[i] >= 'A' && query[i] <= 'Z') ? query[i] + 32 : query[i]);
    for (int k = 0; k < A_COUNT; k++) {
        if (k == A_ASCII) continue;
        char l[64];
        snprintf(l, sizeof l, "%s", APPS[k].label);
        for (char* p = l; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
        if (strstr(l, q)) items[n++] = k;
    }
    int cols = 5;
    float cw = 74 + 56, gx = (SW - (cols * 74 + (cols - 1) * 56)) / 2.f, gy = sy + 38 + 50;
    for (int i = 0; i < n; i++) {
        int c = i % cols, r = i / cols;
        float ix = gx + c * cw, iy = gy + r * (74 + 11 + 18 + 36);
        int hov = in_rect(R((int)ix, (int)iy, 74, 74), mouse_x, mouse_y);
        float s = hov ? 80 : 74, o = (s - 74) / 2;
        app_icon(items[i], ix - o, iy - o, s, -1);
        text_c(F_MED, 13.5f, ix + 37, iy + 74 + 11, T.text, APPS[items[i]].label);
    }
}

static int launcher_hit(int x, int y) {
    int items[12], n = 0;
    char q[64];
    for (int i = 0; i <= queryn; i++) q[i] = (char)((query[i] >= 'A' && query[i] <= 'Z') ? query[i] + 32 : query[i]);
    for (int k = 0; k < A_COUNT; k++) {
        if (k == A_ASCII) continue;
        char l[64];
        snprintf(l, sizeof l, "%s", APPS[k].label);
        for (char* p = l; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
        if (strstr(l, q)) items[n++] = k;
    }
    float cw = 74 + 56, gx = (SW - (5 * 74 + 4 * 56)) / 2.f, gy = 70 + 38 + 50;
    for (int i = 0; i < n; i++) {
        float ix = gx + (i % 5) * cw, iy = gy + (i / 5) * (74 + 11 + 18 + 36);
        if (in_rect(R((int)ix - 20, (int)iy, 114, 74 + 30), x, y)) return items[i];
    }
    return -1;
}

static rect_t cc_rect(void) { return R(SW - 10 - 320, 36, 320, 12 + 104 + 10 + 46 + 10 + 46 + 10 + 70 + 12); }
static rect_t cc_bright_track;
static void cc_tile(float x, float y, float w, float h) {
    glass_rrect(x, y, w, h, 16, T.glass_bg);
    hairline_rrect(x, y, w, h, 16, T.glass_border);
}
static void cc_pill(float x, float y, const char* ic, const char* label, const char* sub, int on) {
    fill_circle(x + 19, y + 19, 19, on ? T.accent : T.track);
    icon(ic, x + 10, y + 10, 18, 2, on ? HEX(0xFFFFFF) : T.text);
    text(F_SEMI, 13.5f, x + 38 + 11, y + 3, T.text, label);
    char cut[40];
    text_fit(F_REG, 11.5f, sub, 82, cut, sizeof cut);
    text(F_REG, 11.5f, x + 38 + 11, y + 20, T.muted, cut);
}
static void draw_control(void) {
    rect_t r = cc_rect();
    shadow(r.x, r.y, r.w, r.h, 22, 24, 60, -16, RGBA(0, 0, 0, P.theme ? 89 : 153));
    glass_rrect(r.x, r.y, r.w, r.h, 22, T.glass_bg);
    hairline_rrect(r.x, r.y, r.w, r.h, 22, T.glass_border);
    float tx = r.x + 12, ty = r.y + 12, tw = (r.w - 24 - 10) / 2.f, th = 104;
    char ip[40], cores[40];
    if (si.net_up) snprintf(ip, sizeof ip, "%u.%u.%u.%u", si.ip >> 24, (si.ip >> 16) & 255, (si.ip >> 8) & 255, si.ip & 255);
    else snprintf(ip, sizeof ip, "Not connected");
    snprintf(cores, sizeof cores, "%u of %u cores", si.online, si.cpus);
    cc_tile(tx, ty, tw, th);
    cc_pill(tx + 14, ty + 14, "wifi", "Network", ip, si.net_up);
    cc_pill(tx + 14, ty + 14 + 38 + 14, "cpu", "Compute", cores, 1);
    cc_tile(tx + tw + 10, ty, tw, th);
    cc_pill(tx + tw + 10 + 14, ty + 14, P.theme == 0 ? "moon" : "sun", "Theme", P.theme == 0 ? "Dark" : "Light", P.theme == 0);
    cc_pill(tx + tw + 10 + 14, ty + 14 + 38 + 14, "bell", "Focus", P.focus ? "On" : "Off", P.focus);
    float y2 = ty + th + 10, fw = r.w - 24;
    cc_tile(tx, y2, fw, 46);
    icon("sun", tx + 14, y2 + 14, 18, 2, T.muted);
    float trx = tx + 14 + 18 + 12, trw = fw - 14 - 18 - 12 - 14;
    cc_bright_track = R((int)trx, (int)y2 + 20, (int)trw, 6);
    fill_rrect(trx, y2 + 20, trw, 6, 3, T.track);
    float k = (P.bright - 20) / 80.f;
    fill_rrect(trx, y2 + 20, trw * k, 6, 3, T.accent);
    shadow(trx + trw * k - 9, y2 + 14, 18, 18, 9, 1, 4, 0, RGBA(0, 0, 0, 89));
    fill_circle(trx + trw * k, y2 + 23, 9, HEX(0xFFFFFF));
    float y3 = y2 + 46 + 10;
    cc_tile(tx, y3, fw, 46);
    icon("volume-x", tx + 14, y3 + 14, 18, 2, with_alpha(T.muted, 0.6f));
    text(F_REG, 13, tx + 14 + 18 + 12, y3 + 15, T.muted, "No sound device yet");
    float y4 = y3 + 46 + 10;
    cc_tile(tx, y4, fw, 70);
    grad_rrect(tx + 14, y4 + 14, 42, 42, 10, HEX(0x7c5cff), HEX(0x2997ff), 160);
    app_glyph("spark", tx + 14, y4 + 14, 42);
    text(F_SEMI, 13.5f, tx + 14 + 42 + 13, y4 + 18, T.text, "Nothing playing");
    text(F_REG, 12, tx + 14 + 42 + 13, y4 + 36, T.muted, "Proxima has no audio yet");
}

static void draw_notif(void) {
    rect_t r = R(SW - 340, 30, 340, SH - 30);
    glass_rrect(r.x, r.y, r.w, r.h, 0, T.glass_bg);
    line_v(r.x, r.y, r.h, with_alpha(T.glass_border, 0.6f));
    float x = r.x + 14, w = r.w - 28, y = r.y + 16;
    cc_tile(x, y, w, 18 + 56 + 8 + 18 + 18);
    text_tnum(F_DISP, 52, x + w / 2 - text_tnum_w(F_DISP, 52, clock_s, -1.5f) / 2, y + 14, T.text, clock_s, -1.5f);
    text_c(F_REG, 14, x + w / 2, y + 18 + 56 + 8, T.muted, date_long);
    y += 18 + 56 + 8 + 18 + 18 + 14;
    float hw = (w - 12) / 2;
    cc_tile(x, y, hw, 104);
    int yy, mo, d, wd, hh, mi;
    local_time(&yy, &mo, &d, &wd, &hh, &mi);
    char wds[8], ds[8];
    snprintf(wds, sizeof wds, "%.3s", WD[wd]);
    for (char* p = wds; *p; p++) if (*p >= 'a') *p -= 32;
    snprintf(ds, sizeof ds, "%d", d);
    text(F_SEMI, 12, x + 16, y + 16, T.muted, wds);
    text(F_SEMI, 34, x + 16, y + 32, T.accent, ds);
    text(F_REG, 12.5f, x + 16, y + 76, T.text, MO[mo]);
    cc_tile(x + hw + 12, y, hw, 104);
    text(F_SEMI, 12, x + hw + 12 + 16, y + 16, T.muted, "CPU");
    icon("cpu", x + hw + 12 + 16, y + 40, 20, 2, HEX(0x34d27b));
    char pct[8];
    snprintf(pct, sizeof pct, "%d%%", cpu_now());
    text_tnum(F_SEMI, 22, x + hw + 12 + 16 + 26, y + 36, T.text, pct, 0);
    char sub[40];
    px_desk_proc_t pl[32];
    snprintf(sub, sizeof sub, "%u cores \xC2\xB7 %d programs", si.online, sys_procs(pl, 32));
    text(F_REG, 12, x + hw + 12 + 16, y + 76, T.muted, sub);
    y += 104 + 14;
    text(F_SEMI, 12.5f, x + 6, y + 2, T.muted, nnotes ? "Notifications" : "No notifications");
    if (nnotes) text_r(F_SEMI, 12.5f, x + w - 6, y + 2, T.accent, "Clear");
    y += 30;
    for (int i = 0; i < nnotes && y < SH - 80; i++) {
        cc_tile(x, y, w, 64);
        app_icon(notes[i].app, x + 13, y + 14, 36, 10);
        text(F_SEMI, 13.5f, x + 13 + 36 + 12, y + 13, T.text, notes[i].title);
        uint64_t m = (now_ms() - notes[i].at) / 60000;
        char ago[16];
        if (m < 1) snprintf(ago, sizeof ago, "now"); else if (m < 60) snprintf(ago, sizeof ago, "%dm", (int)m); else snprintf(ago, sizeof ago, "%dh", (int)(m / 60));
        text_r(F_REG, 11, x + w - 13, y + 15, T.muted, ago);
        char cut[96];
        text_fit(F_REG, 12.5f, notes[i].body, w - 13 - 36 - 12 - 13, cut, sizeof cut);
        text(F_REG, 12.5f, x + 13 + 36 + 12, y + 33, T.muted, cut);
        y += 64 + 14;
    }
}

static void draw_toast(void) {
    if (toast < 0 || toast >= nnotes || overlay == OV_NOTIF || P.focus) return;
    rect_t r = R(SW - 10 - 320, 40, 320, 62);
    shadow(r.x, r.y, r.w, r.h, 16, 24, 60, -16, RGBA(0, 0, 0, P.theme ? 89 : 153));
    glass_rrect(r.x, r.y, r.w, r.h, 16, T.glass_strong);
    hairline_rrect(r.x, r.y, r.w, r.h, 16, T.glass_border);
    app_icon(notes[toast].app, r.x + 13, r.y + 13, 36, 10);
    text(F_SEMI, 13.5f, r.x + 13 + 36 + 12, r.y + 12, T.text, notes[toast].title);
    char cut[96];
    text_fit(F_REG, 12.5f, notes[toast].body, r.w - 13 - 36 - 12 - 13, cut, sizeof cut);
    text(F_REG, 12.5f, r.x + 13 + 36 + 12, r.y + 32, T.muted, cut);
}

// --- Lock screen --------------------------------------------------------------------------
static const char* lock_name(void) {
    if (!si.users) return "root";
    int i = lock_who < (int)si.users && lock_who < 4 ? lock_who : 0;
    return si.names[i][0] ? si.names[i] : "user";
}

static void draw_lock(void) {
    blit_surface(wall_lock, 0, 0);
    fill_rect(R(0, 0, SW, SH), RGBA(0, 0, 0, 71));
    col_t w = HEX(0xFFFFFF);
    // top: the lock and PROXIMA OS
    float tw = 15 + 8 + text_w(F_MED, 15, "PROXIMA OS");
    float x = (SW - tw) / 2;
    icon("lock", x, 70 + 2, 15, 2, with_alpha(w, 0.9f));
    text(F_MED, 15, x + 23, 70, with_alpha(w, 0.9f), "PROXIMA OS");
    // middle: the clock and the date
    float cw = text_tnum_w(F_DISP, 96, clock_s, -2);
    float mid = SH / 2.f - 70;
    text_tnum(F_DISP, 96, (SW - cw) / 2, mid, w, clock_s, -2);
    text_c(F_MED, 22, SW / 2.f, mid + 96 + 8, with_alpha(w, 0.92f), date_long);
    // bottom: who, the password, the hint
    float by = SH - 80 - (76 + 16 + 21 + 16 + 42 + 16 + 4 + 17);
    shadow(SW / 2.f - 38, by, 76, 76, 38, 8, 30, 0, RGBA(0, 0, 0, 77));
    grad_rrect(SW / 2.f - 38, by, 76, 76, 38, HEX(0x7c5cff), HEX(0x2997ff), 160);
    icon("user", SW / 2.f - 19, by + 19, 38, 2, w);
    text_c(F_SEMI, 17, SW / 2.f, by + 76 + 16, w, lock_name());
    float fy = by + 76 + 16 + 21 + 16, fw = 18 + 180 + 8 + 34 + 4, fx = (SW - fw) / 2 + (lock_bad ? (float)((lock_bad % 2) ? 8 : -8) : 0);
    glass_rrect(fx, fy, fw, 42, 21, RGBA(255, 255, 255, 46));
    hairline_rrect(fx, fy, fw, 42, 21, RGBA(255, 255, 255, 77));
    if (pwn) {
        for (int i = 0; i < pwn && i < 22; i++) fill_circle(fx + 18 + 4 + i * 9, fy + 21, 3.2f, w);
    } else {
        const char* ph = lock_wait ? "Checking\xE2\x80\xA6" : !si.users ? "No password set" : lock_bad ? "Wrong password" : "Enter Password";
        text(F_REG, 14, fx + 18, fy + 12, with_alpha(w, 0.7f), ph);
    }
    fill_circle(fx + fw - 4 - 17, fy + 21, 17, RGBA(255, 255, 255, 64));
    icon("chevron-r", fx + fw - 4 - 17 - 9, fy + 12, 18, 2, w);
    text_c(F_REG, 13.5f, SW / 2.f, fy + 42 + 16 + 4, with_alpha(w, 0.7f),
           si.users ? "Type your password and press Enter" : "Press Enter or click anywhere to unlock");
}

static void unlock(void) {
    locked = 0;
    pwn = 0;
    memset(pw, 0, sizeof pw);
    lock_bad = 0;
    damage_all();
}

// The console's login: the name, then the password (the kernel does not
// echo or log it), the same as typing them at the console
static void lock_submit(void) {
    if (!si.users) { unlock(); return; }
    if (!pwn || lock_wait) return;
    char buf[160];
    int n = 0;
    for (int i = 0; i < 40; i++) buf[n++] = '\b';
    n += snprintf(buf + n, sizeof buf - (size_t)n, "login %s\n", lock_name());
    memcpy(buf + n, pw, (size_t)pwn);
    n += pwn;
    buf[n++] = '\n';
    sys_type(buf, n);
    memset(buf, 0, sizeof buf);
    memset(pw, 0, sizeof pw);
    pwn = 0;
    lock_wait = 1;
    lock_sent = now_ms();
    damage_all();
}

static void lock_now(void) {
    overlay = OV_NONE;
    menu_open = -1;
    if (si.users && !si.locked) sys_type("logout\n", 7);
    locked = 1;
    lock_bad = 0;
    damage_all();
}

// --- The frame ------------------------------------------------------------------------------
static uint32_t* scr;             // what the screen shows: the frame and the cursor
static rect_t cur_r;

static void render(rect_t d) {
    clip = d;
    plutovg_canvas_save(cv);
    plutovg_canvas_clip_rect(cv, (float)d.x, (float)d.y, (float)d.w, (float)d.h);
    blit_surface(wall, 0, 0);
    if (locked) {
        draw_lock();
    } else {
        win_t* order[MAXWIN];
        int n = 0;
        for (int i = 0; i < nwin; i++) if (!wins[i].min) order[n++] = &wins[i];
        for (int i = 1; i < n; i++) for (int j = i; j > 0 && order[j]->z < order[j - 1]->z; j--) { win_t* t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
        win_t* f = front();
        for (int i = 0; i < n; i++) draw_window(order[i], order[i] == f);
        if (overlay == OV_LAUNCH) draw_launcher();
        else {
            draw_menubar();
            draw_dock();
            draw_toast();
            if (overlay == OV_SPOT) draw_spotlight();
            if (overlay == OV_CONTROL) draw_control();
            if (overlay == OV_NOTIF) draw_notif();
            draw_menu();
        }
    }
    if (P.bright < 100) dim_rect(d, (100 - P.bright) / 180.f);
    plutovg_canvas_restore(cv);
    clip = R(0, 0, SW, SH);
}

// The arrow: white with a dark edge, 12 x 19
static const char* ARROW[19] = {
    "X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X", "X.......X", "X........X",
    "X.........X", "X......XXXXX", "X...X..X", "X..XX..X", "X.X  X..X", "XX   X..X", "X     X..X", "      X..X", "       XX",
};
static void put_cursor(void) {
    cur_r = R(mouse_x, mouse_y, 12, 19);
    for (int y = 0; y < 19; y++) {
        int py = mouse_y + y;
        if (py >= SH) break;
        for (int x = 0; ARROW[y][x]; x++) {
            int px = mouse_x + x;
            if (px >= SW) break;
            char c = ARROW[y][x];
            if (c == 'X') scr[(size_t)py * SW + px] = 0xFF101010;
            else if (c == '.') scr[(size_t)py * SW + px] = 0xFFFFFFFF;
        }
    }
}

static void show(rect_t r) {           // frame -> screen copy (+ cursor) -> the screen
    r = rect_and(r, R(0, 0, SW, SH));
    if (rect_empty(r)) return;
    for (int y = r.y; y < r.y + r.h; y++) memcpy(scr + (size_t)y * SW + r.x, fb + (size_t)y * SW + r.x, (size_t)r.w * 4);
    if (!rect_empty(rect_and(r, R(mouse_x, mouse_y, 12, 19)))) put_cursor();
    px_desk_rect_t q = { (uint64_t)(uintptr_t)scr, SW, r.x, r.y, r.w, r.h };
    sys_desk(DESK_PRESENT, &q);
}

static void move_cursor(int nx, int ny) {
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > SW - 1) nx = SW - 1;
    if (ny > SH - 1) ny = SH - 1;
    if (nx == mouse_x && ny == mouse_y) return;
    rect_t old = R(mouse_x, mouse_y, 12, 19);
    mouse_x = nx; mouse_y = ny;
    show(old);
    show(R(mouse_x, mouse_y, 12, 19));
}

// --- Input -------------------------------------------------------------------------------------
static int win_at(int x, int y) {
    int best = -1;
    for (int i = 0; i < nwin; i++) {
        if (wins[i].min || !in_rect(win_rect(&wins[i]), x, y)) continue;
        if (best < 0 || wins[i].z > wins[best].z) best = i;
    }
    return best;
}

static void hover_update(void) {
    int hd = -1;
    if (!locked && overlay != OV_LAUNCH) {
        int it[12], n = dock_items(it);
        for (int i = 0; i <= n; i++) if (in_rect(dock_slot(i, n), mouse_x, mouse_y)) hd = i;
        if (hd >= 0) { int w = win_at(mouse_x, mouse_y); if (w >= 0 && in_rect(win_rect(&wins[w]), mouse_x, mouse_y) && !in_rect(dock_rect(), mouse_x, mouse_y)) hd = -1; }
    }
    if (hd != hover_dock) { hover_dock = hd; damage(dock_damage()); }
    int hm = -1;
    if (!locked && overlay != OV_LAUNCH && mouse_y < 30) {
        for (int i = 0; i < mb_n; i++) if (in_rect(mb_hit[i], mouse_x, mouse_y)) hm = i;
        if (in_rect(mbr_logo, mouse_x, mouse_y)) hm = 99;
    }
    if (hm != hover_menu) {
        hover_menu = hm;
        if (menu_open >= 0 && hm >= 0 && hm != 99 && mb_kind[hm] != menu_open) { menu_open = mb_kind[hm]; menu_x = mb_hit[hm].x; menu_hover = -1; damage(R(0, 0, SW, 400)); }
        damage(R(0, 0, SW, 30));
    }
    if (menu_open >= 0) {
        int mh = menu_hit(mouse_x, mouse_y);
        if (mh < -1) mh = -1;
        if (mh != menu_hover) { menu_hover = mh; damage(menu_rect(menu_open)); }
    }
    // traffic lights and the Windows buttons light up under the pointer
    win_t* f = front();
    static int was_over = 0;
    int over = f && !locked && in_rect(R(win_rect(f).x, win_rect(f).y, win_rect(f).w, 42), mouse_x, mouse_y);
    if (over || was_over) damage(R(win_rect(f ? f : &wins[0]).x, win_rect(f ? f : &wins[0]).y, win_rect(f ? f : &wins[0]).w, 42));
    was_over = over;
    if (overlay == OV_LAUNCH) damage_all();
}

static void click(int x, int y) {
    if (locked) {
        if (lock_wait) return;
        // the name: the next account, when there are several
        if (si.users > 1 && in_rect(R(SW / 2 - 120, SH - 80 - 132 + 76, 240, 30), x, y)) { lock_who = (lock_who + 1) % (si.users < 4 ? (int)si.users : 4); damage_all(); return; }
        if (!si.users) { unlock(); return; }
        float fw = 18 + 180 + 8 + 34 + 4, fx = (SW - fw) / 2, fy = SH - 80 - (76 + 16 + 21 + 16 + 42 + 16 + 4 + 17) + 76 + 16 + 21 + 16;
        if (in_rect(R((int)(fx + fw - 40), (int)fy, 40, 42), x, y)) lock_submit();
        return;
    }
    if (menu_open >= 0) {
        int h = menu_hit(x, y);
        if (h >= 0) {
            mi_t m[20];
            menu_items(menu_open, m);
            int a = m[h].act;
            menu_open = -1;
            damage_all();
            if (a) menu_act(a);
            return;
        }
        if (h == -1) return;
        int on_bar = 0;
        for (int i = 0; i < mb_n; i++) if (in_rect(mb_hit[i], x, y)) on_bar = 1;
        menu_open = -1;
        damage_all();
        if (!on_bar) return;
    }
    if (overlay == OV_LAUNCH) {
        int a = launcher_hit(x, y);
        overlay = OV_NONE;
        queryn = 0; query[0] = 0;
        damage_all();
        if (a >= 0) open_app(a);
        return;
    }
    if (overlay == OV_SPOT) {
        int res[12], n = spot_results(res);
        float w = 580, sx = (SW - w) / 2, sy = SH * 0.16f;
        for (int i = 0; i < n; i++) if (in_rect(R((int)sx + 8, (int)(sy + 70 + i * 46), (int)w - 16, 44), x, y)) { overlay = OV_NONE; open_app(res[i]); return; }
        if (!in_rect(R((int)sx, (int)sy, (int)w, 62 + (n ? 17 + n * 46 : 0)), x, y)) { overlay = OV_NONE; damage_all(); }
        return;
    }
    if (overlay == OV_CONTROL) {
        rect_t r = cc_rect();
        if (!in_rect(r, x, y)) { overlay = OV_NONE; damage_all(); return; }
        float tx = r.x + 12, ty = r.y + 12, tw = (r.w - 24 - 10) / 2.f;
        if (in_rect(R((int)(tx + tw + 10), (int)ty, (int)tw, 52), x, y)) { P.theme = !P.theme; theme_apply(); if (P.wall) wall_build(); prefs_save(); damage_all(); }
        else if (in_rect(R((int)(tx + tw + 10), (int)ty + 52, (int)tw, 52), x, y)) { P.focus = !P.focus; prefs_save(); damage_all(); }
        else if (in_rect(R((int)tx, (int)ty, (int)tw, 52), x, y)) { overlay = OV_NONE; open_app(A_SETTINGS); }
        else if (in_rect(R(cc_bright_track.x - 10, cc_bright_track.y - 14, cc_bright_track.w + 20, 34), x, y)) slider_drag = 1;
        return;
    }
    if (overlay == OV_NOTIF) {
        rect_t r = R(SW - 340, 30, 340, SH - 30);
        if (!in_rect(r, x, y)) { overlay = OV_NONE; damage_all(); return; }
        float cy = 30 + 16 + 18 + 56 + 8 + 18 + 18 + 14 + 104 + 14;
        if (y > cy - 4 && y < cy + 20 && x > SW - 100) { nnotes = 0; toast = -1; damage_all(); }
        return;
    }
    // the menu bar
    if (y < 30) {
        for (int i = 0; i < mb_n; i++)
            if (in_rect(mb_hit[i], x, y)) { menu_open = mb_kind[i]; menu_x = mb_hit[i].x; menu_hover = -1; damage_all(); return; }
        if (in_rect(mbr_logo, x, y)) { overlay = OV_LAUNCH; queryn = 0; query[0] = 0; damage_all(); return; }
        if (in_rect(mbr_cpu, x, y)) { open_app(A_MONITOR); return; }
        if (in_rect(mbr_ctl, x, y) || in_rect(mbr_wifi, x, y)) { overlay = overlay == OV_CONTROL ? OV_NONE : OV_CONTROL; damage_all(); return; }
        if (in_rect(mbr_search, x, y)) { overlay = OV_SPOT; queryn = 0; query[0] = 0; damage_all(); return; }
        if (in_rect(mbr_clock, x, y)) { overlay = OV_NOTIF; damage_all(); return; }
        return;
    }
    // the toast
    if (toast >= 0 && in_rect(R(SW - 330, 40, 320, 62), x, y)) { int a = notes[toast].app; toast = -1; damage_all(); open_app(a); return; }
    // the dock
    int it[12], n = dock_items(it);
    if (in_rect(dock_rect(), x, y)) {
        for (int i = 0; i <= n; i++)
            if (in_rect(dock_slot(i, n), x, y)) {
                if (i == n) { overlay = OV_LAUNCH; queryn = 0; query[0] = 0; damage_all(); }
                else open_app(it[i]);
                return;
            }
        return;
    }
    // windows
    int wi = win_at(x, y);
    if (wi < 0) return;
    win_t* w = &wins[wi];
    raise_win(w);
    damage(win_bounds(w));
    int id = w->id;
    int ch = chrome_hit(w, x, y);
    rect_t r = win_rect(w);
    int tb = P.chrome ? 40 : 42;
    if (ch == 0) { close_win(wi); return; }
    if (ch == 1) { w->min = 1; damage_all(); return; }
    if (ch == 2) { w->max = !w->max; damage_all(); return; }
    if (y < r.y + tb) {
        static uint64_t last_tb; static int last_id;
        if (last_id == id && now_ms() - last_tb < 400) { w->max = !w->max; damage_all(); last_tb = 0; return; }
        last_tb = now_ms(); last_id = id;
        if (!w->max) { drag = 1; drag_win = id; drag_dx = x - w->x; drag_dy = y - w->y; }
        return;
    }
    if (!w->max && x >= r.x + r.w - 16 && y >= r.y + r.h - 16) { drag = 2; drag_win = id; drag_w0 = w->w; drag_h0 = w->h; drag_mx = x; drag_my = y; return; }
    if (app_click(w, win_body(w), x, y, 1)) damage(win_body(w));
}

static win_t* win_by_id(int id) { for (int i = 0; i < nwin; i++) if (wins[i].id == id) return &wins[i]; return NULL; }

static void pointer_move(int x, int y) {
    if (drag) {
        win_t* w = win_by_id(drag_win);
        if (!w) { drag = 0; return; }
        damage(win_bounds(w));
        if (drag == 1) {
            int nx = x - drag_dx, ny = y - drag_dy;
            if (ny < 30) ny = 30;
            if (nx < 80 - w->w) nx = 80 - w->w;
            if (nx > SW - 80) nx = SW - 80;
            if (ny > SH - 60) ny = SH - 60;
            w->x = nx; w->y = ny;
        } else {
            w->w = drag_w0 + x - drag_mx; w->h = drag_h0 + y - drag_my;
            if (w->w < 360) w->w = 360;
            if (w->h < 240) w->h = 240;
        }
        damage(win_bounds(w));
        return;
    }
    if (slider_drag) {
        float k = (x - cc_bright_track.x) / (float)cc_bright_track.w;
        int b = 20 + (int)(k * 80 + 0.5f);
        if (b < 20) b = 20;
        if (b > 100) b = 100;
        if (b != P.bright) { P.bright = b; damage_all(); }
        return;
    }
}

static void key(char c) {
    if (locked) {
        if (lock_wait) return;
        if (c == '\n') lock_submit();
        else if (c == '\b') { if (pwn) pw[--pwn] = 0; }
        else if ((unsigned char)c >= 32 && pwn < 63) { pw[pwn++] = c; lock_bad = 0; }
        damage(R(0, SH / 2, SW, SH / 2));
        return;
    }
    if (overlay == OV_SPOT || overlay == OV_LAUNCH) {
        if (c == '\n') {
            int a = -1;
            if (overlay == OV_SPOT) { int res[12]; if (spot_results(res)) a = res[0]; }
            else { int items[12]; (void)items; for (int k = 0; k < A_COUNT && a < 0; k++) {
                char l[64]; snprintf(l, sizeof l, "%s", APPS[k].label); for (char* p = l; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
                char q[64]; for (int i = 0; i <= queryn; i++) q[i] = (char)((query[i] >= 'A' && query[i] <= 'Z') ? query[i] + 32 : query[i]);
                if (k != A_ASCII && strstr(l, q)) a = k; } }
            overlay = OV_NONE; queryn = 0; query[0] = 0;
            damage_all();
            if (a >= 0) open_app(a);
            return;
        }
        if (c == '\b') { if (queryn) query[--queryn] = 0; else { overlay = OV_NONE; } }
        else if ((unsigned char)c >= 32 && queryn < 60) { query[queryn++] = c; query[queryn] = 0; }
        damage_all();
        return;
    }
    win_t* f = front();
    if (f && app_key(f, c)) { damage(win_body(f)); return; }
    // typing on the empty desktop starts a search (there is no Ctrl+Space:
    // the kernel's keyboard driver passes no Ctrl yet)
    if (!f && (unsigned char)c > 32 && c != '\b') {
        overlay = OV_SPOT; queryn = 0;
        query[queryn++] = c; query[queryn] = 0;
        damage_all();
    }
}

void app_ticks_all(void);
void shell_lock(void) { lock_now(); }

// --- Main ----------------------------------------------------------------------------------------
int main(void) {
    if (sys_init() < 0) {
        printf("desktop: start it with the keys, the pointer and the screen: run +keys +mouse +screen desktop.elf\n");
        return 1;
    }
    prefs_load();
    theme_apply();
    gfx_init();
    text_init();
    scr = (uint32_t*)aligned_alloc(64, (size_t)SW * SH * 4);
    memset(scr, 0, (size_t)SW * SH * 4);
    sys_info();
    clock_tick();
    wall_build();
    sys_text_pull();
    damage_all();
    uint64_t next_tick = now_ms();
    int prev_net = si.net_up, prev_asking = 0;
    for (;;) {
        if (!rect_empty(dirty)) {
            rect_t d = dirty;
            dirty = R(0, 0, 0, 0);
            render(d);
            show(d);
        }
        uint64_t t = now_ms();
        uint32_t wait = next_tick > t ? (uint32_t)(next_tick - t) : 0;
        if (drag || slider_drag) wait = wait > 16 ? 16 : wait;
        int w = sys_wait(wait ? wait : 1);
        if (w == -9) break;
        if (w > 0 && (w & DESK_W_KEYS)) {
            char k[64];
            int n = sys_keys(k, sizeof k);
            if (n == -9) break;
            for (int i = 0; i < n; i++) key(k[i]);
        }
        if (w > 0 && (w & DESK_W_PTR)) {
            px_ptr_ev_t ev[16];
            int n = sys_ptr(ev, 16);
            if (n == -9) break;
            int nx = mouse_x, ny = mouse_y;
            for (int i = 0; i < n; i++) {
                nx += ev[i].dx; ny -= ev[i].dy;
                if (nx < 0) nx = 0;
                if (ny < 0) ny = 0;
                if (nx > SW - 1) nx = SW - 1;
                if (ny > SH - 1) ny = SH - 1;
                int b = ev[i].buttons & 1;
                if (b != buttons) {
                    move_cursor(nx, ny);
                    if (b) click(nx, ny);
                    else {
                        if (drag || slider_drag) { if (slider_drag) prefs_save(); damage_all(); }
                        drag = 0; slider_drag = 0;
                        win_t* f = front();
                        if (f && in_rect(win_body(f), nx, ny)) app_click(f, win_body(f), nx, ny, 0);
                    }
                    buttons = b;
                }
            }
            if (nx != mouse_x || ny != mouse_y) {
                pointer_move(nx, ny);
                move_cursor(nx, ny);
                hover_update();
            }
        }
        if (w > 0 && (w & DESK_W_TEXT)) {
            int before = tl_ver;
            sys_text_pull();
            if (tl_ver != before) for (int i = 0; i < nwin; i++) if (wins[i].app == A_TERMINAL && !wins[i].min) damage(win_body(&wins[i]));
        }
        t = now_ms();
        if (t >= next_tick) {
            next_tick = t + 1000;
            sys_info();
            memmove(cpu_hist, cpu_hist + 1, sizeof cpu_hist[0] * 39);
            cpu_hist[39] = (float)cpu_now();
            if (clock_tick()) damage(R(0, 0, SW, 30)), damage(R(SW - 340, 30, 340, 200)), locked ? damage_all() : (void)0;
            damage(mbr_cpu);
            app_ticks_all();
            for (int i = 0; i < nwin; i++) if (!wins[i].min) app_tick(&wins[i], win_body(&wins[i]));
            for (int i = 0; i < nwin; i++) if (wins[i].app == A_TERMINAL && !wins[i].min) damage(win_body(&wins[i]));
            if (toast >= 0 && t > toast_until) { toast = -1; damage(R(SW - 340, 36, 340, 90)); }
            if (si.net_up && !prev_net) {
                char b[64];
                snprintf(b, sizeof b, "Connected as %u.%u.%u.%u", si.ip >> 24, (si.ip >> 16) & 255, (si.ip >> 8) & 255, si.ip & 255);
                notify(A_SETTINGS, "Network", b);
            }
            prev_net = si.net_up;
            if (si.asking && !prev_asking) {
                notify(A_TERMINAL, "A program is asking", "The question is in Terminal: press y or n");
                open_app(A_TERMINAL);
            }
            prev_asking = si.asking;
            // the console's login answered
            if (lock_wait && (!si.locked || (!si.prompting && t - lock_sent > 600))) {
                lock_wait = 0;
                if (!si.locked) unlock();
                else { lock_bad = 1; damage_all(); }
            }
            if (!locked && si.users && si.locked && !lock_wait) { locked = 1; damage_all(); }
        }
        if (lock_bad && lock_bad < 6 && !lock_wait) { lock_bad++; damage(R(0, SH / 2, SW, SH / 2)); }
    }
    return 0;
}
