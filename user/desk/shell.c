// shell.c - the desktop itself: lock screen, menu bar, dock, windows,
// Control Center, Launchpad, Search, notifications, the cursor, and the
// main loop. Sizes, colors and words follow the design (styles.css,
// desktop.jsx, overlays.jsx). Unavailable controls are omitted or marked.
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "desk.h"
#include "../proxima.h"
#include "lock.h"
#include "shelf.h"
static void drag_chip_draw(void);

float text_tnum(int f, float size, float x, float y, col_t c, const char* s, float ls);
float text_tnum_w(int f, float size, const char* s, float ls);
float font_line(int f, float size);

prefs_t P = { .bright = 100, .tz = 540, .lockface = 7, .gallery = GALLERY_DEFAULT, .volume=60 };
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
    // Teal (stage 70, after CachyOS's desktops): a teal accent on the Nord
    // palette's greys (Nord, MIT, Arctic Ice Studio): polar night when dark,
    // snow storm when light
    if (P.palette == 1) {
        int a = P.tone == 2 ? 245 : 0;
        if (P.theme == 0) {
            T.accent = HEX(0x1fc7a2); T.accent_soft = RGBA(31, 199, 162, 46);
            T.text = HEX(0xeceff4); T.muted = HEX(0xa9b1c1); T.faint = HEX(0x6f7890);
            T.surface = HEX(0x2e3440); T.surface2 = HEX(0x3b4252); T.surface3 = HEX(0x434c5e);
            T.glass_bg = RGBA(46, 52, 64, a ? a : 150); T.glass_strong = RGBA(46, 52, 64, a ? a : 205);
            T.window_bg = RGBA(41, 46, 57, a ? 250 : 214); T.titlebar = RGBA(59, 66, 82, 160);
            T.menubar_bg = RGBA(36, 41, 51, a ? 217 : 150); T.dock_bg = RGBA(46, 52, 64, a ? 209 : 112);
            T.track = RGBA(216, 222, 233, 41);
        } else {
            T.accent = HEX(0x13a386); T.accent_soft = RGBA(19, 163, 134, 36);
            T.text = HEX(0x2e3440); T.muted = HEX(0x5e6779); T.faint = HEX(0x8a93a5);
            T.surface = HEX(0xeceff4); T.surface2 = HEX(0xe5e9f0); T.surface3 = HEX(0xd8dee9);
            T.glass_bg = RGBA(236, 239, 244, a ? a : 165); T.glass_strong = RGBA(236, 239, 244, a ? a : 205);
            T.window_bg = RGBA(236, 239, 244, a ? 250 : 222); T.titlebar = RGBA(229, 233, 240, 185);
            T.menubar_bg = RGBA(236, 239, 244, a ? 217 : 135); T.menubar_text = HEX(0x2e3440); T.dock_bg = RGBA(236, 239, 244, a ? 204 : 115);
        }
    }
    if(P.high_contrast) {
        T.muted=mix(T.muted,T.text,.45f);
        T.faint=mix(T.faint,T.text,.44f);
        T.hairline=with_alpha(T.text,.28f);
        T.hairline_soft=with_alpha(T.text,.17f);
    }
}

// --- Settings, kept on the disk --------------------------------------------------
#ifdef DESK_HOST   // the build machine's test (host/): next to the shots
static const char* PREF_PATHS[] = { "desk.cfg", "desk.cfg" };
#else
static const char* PREF_PATHS[] = { "/APPS/PROXIMA.DESKTOP/DESK.CFG", "/DESK.CFG" };
#endif
void prefs_load(void) {
    for (int i = 0; i < 2; i++) {
        FILE* f = fopen(PREF_PATHS[i], "rb");
        if (!f) continue;
        prefs_t p = P;   // a file from before stage 70 is shorter: the rest stays as it was
        size_t n = fread(&p, 1, sizeof p, f);
        if (n >= offsetof(prefs_t, lockclk) && p.bright >= 20 && p.bright <= 100) P = p;
        if (P.volume<0 || P.volume>100) P.volume=60;
        if ((unsigned)P.read_size>2) P.read_size=0;
        if ((unsigned)P.high_contrast>1) P.high_contrast=0;
        if ((unsigned)P.ui_face>1) P.ui_face=0;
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

// --- Motion (stage 70) ------------------------------------------------------------
// Things that move are worked out once per frame from the time; while any
// moves, the loop draws about 60 frames a second, and sleeps otherwise.
static uint64_t t_now, t_prev;
static int busy;                     // something is moving: another frame soon
static float clamp01(float t) { return t < 0 ? 0 : t > 1 ? 1 : t; }
static float ease_out(float t) { t = clamp01(t); float u = 1 - t; return 1 - u * u * u; }
static float ease_io(float t) { t = clamp01(t); return t < 0.5f ? 4 * t * t * t : 1 - powf(-2 * t + 2, 3) / 2; }
// a little past the end and back, like a spring
static float ease_back(float t) { t = clamp01(t); float c = 1.4f, u = t - 1; return 1 + (c + 1) * u * u * u + c * u * u; }
static int dur(int ms) { return P.motion ? 1 : ms; }
// v moves toward target, most of the way in about tau ms
static float approach(float v, float target, float tau) {
    float dt = (float)(t_now - t_prev);
    if (P.motion) return target;
    if (dt > 120) dt = 120;
    float k = 1 - expf(-dt / tau);
    v += (target - v) * k;
    if (fabsf(target - v) < 0.002f) return target;
    busy = 1;
    return v;
}
static rect_t lerp_rect(rect_t a, rect_t b, float e) {
    return R((int)lroundf(a.x + (b.x - a.x) * e), (int)lroundf(a.y + (b.y - a.y) * e),
             (int)lroundf(a.w + (b.w - a.w) * e), (int)lroundf(a.h + (b.h - a.h) * e));
}

// --- State ----------------------------------------------------------------------
#define MAXWIN (A_COUNT + 16)        // stage 73: programs' windows too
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
static int search_row;
static char clipboard[4096];
void desk_copy(const char* s,int bytes) {
    if (!s || bytes<0 || (size_t)bytes>=sizeof clipboard) return;
    memmove(clipboard,s,(size_t)bytes);
    memset(clipboard+bytes,0,sizeof clipboard-(size_t)bytes);
}
const char* desk_paste(void) { return clipboard; }
static int menu_open = -1;          // which menu bar menu
static int menu_x;
static int drag = 0, drag_win = -1, drag_dx, drag_dy, drag_w0, drag_h0, drag_mx, drag_my;
static int slider_drag;
static int hover_dock = -1, hover_menu = -1;
static int buttons;
float cpu_hist_pub[40];
#define cpu_hist cpu_hist_pub
static char clock_s[16], date_short[32], date_long[48];
static char lock_s[8];                 // "9:41" for the lock screen
static int last_min = -1;

typedef struct { int app; char title[48]; char body[96]; uint64_t at; } note_t;
static note_t notes[12];
static int nnotes;
static int toast = -1;
static uint64_t toast_until;

static int isl_notice(int app, const char* title, const char* body);
static rect_t isl_damage_rect(void);
void notify(int app, const char* title, const char* body) {
    memmove(&notes[1], &notes[0], sizeof notes[0] * 11);
    notes[0].app = app;
    snprintf(notes[0].title, sizeof notes[0].title, "%s", title);
    snprintf(notes[0].body, sizeof notes[0].body, "%s", body);
    notes[0].at = now_ms();
    if (nnotes < 12) nnotes++;
    if (!P.focus && !locked && !isl_notice(app, title, body)) { toast = 0; toast_until = now_ms() + 4200; damage(R(SW - 340, 36, 340, 90)); }
}

// --- Windows -------------------------------------------------------------------------
static int dock_foot(void) { return P.dock == 2 ? 40 : P.dock == 1 ? 112 : 124; }
static int dock_rail(void) { return P.dock == 2 ? 88 : 6; }

// Snapping and manual resizing must leave the same room for app controls.
static void win_min_size(win_t* w) {
    int mw = 360, mh = 240;
    switch (w->app) {
    case A_MUSIC: mw = 790; mh = 520; break;
    case A_CALENDAR: mw = 620; mh = 428; break;
    case A_CALC: mh = 400; break;
    case A_NOTES: mw = 530; mh = 360; break;
    case A_SETTINGS: mw = 620; mh = 482; break;
    case A_PHOTOS: case A_CLOCK: mw = 560; mh = 436; break;
    }
    if (w->w < mw) w->w = mw;
    if (w->h < mh) w->h = mh;
}

static rect_t win_rect(win_t* w) {
    if (w->max) return R(dock_rail(), 34, SW - dock_rail() - 6, SH - dock_foot());
    return R(w->x, w->y, w->w, w->h);
}
rect_t win_body(win_t* w) {
    rect_t r = win_rect(w);
    if (w->app==A_MUSIC && !P.chrome) return r;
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

static win_t* win_by_id(int id);

// --- Windows on the move (stage 70) ---------------------------------------------------
// A window that opens, closes, goes to the dock or comes back is drawn once
// into a picture, and the picture moves (and fades) while the real window waits.
enum { WA_OPEN, WA_CLOSE, WA_MIN, WA_RESTORE, WA_ZOOM };
typedef struct { int on, kind, id; plutovg_surface_t* snap; rect_t a, b, last; float k; uint64_t t0; int ms, w0, h0; } wan_t;
static wan_t wan[6];
static void draw_window(win_t* w, int focused);
static rect_t dock_icon_of(int app);

static rect_t shrink(rect_t r, float k) { int w = (int)(r.w * k), h = (int)(r.h * k); return R(r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h); }
static rect_t wan_bounds(rect_t r) { return R(r.x - 70, r.y - 50, r.w + 140, r.h + 150); }

static plutovg_surface_t* snap_win(win_t* w) {
    rect_t r = win_rect(w), keep = clip;
    clip = rect_and(r, R(0, 0, SW, SH));
    plutovg_canvas_save(cv);
    plutovg_canvas_clip_rect(cv, (float)clip.x, (float)clip.y, (float)clip.w, (float)clip.h);
    blit_surface(wall, 0, 0);
    draw_window(w, 1);
    plutovg_canvas_restore(cv);
    clip = keep;
    damage(r);
    return snap_rect(r, 14);
}

static void wan_start(win_t* w, int kind, rect_t from) {
    if (P.motion) return;
    wan_t* a = NULL;
    for (int i = 0; i < 6; i++) if (wan[i].on && wan[i].id == w->id) a = &wan[i];
    if (a) { damage(wan_bounds(a->last)); plutovg_surface_destroy(a->snap); a->on = 0; }
    for (int i = 0; i < 6 && !a; i++) if (!wan[i].on) a = &wan[i];
    if (!a) return;
    rect_t r = win_rect(w), ic = dock_icon_of(w->app);
    a->kind = kind;
    a->id = w->id;
    a->t0 = now_ms();
    a->w0 = r.w; a->h0 = r.h;
    switch (kind) {
    case WA_OPEN: a->a = rect_empty(ic) ? shrink(r, 0.9f) : ic; a->b = r; a->ms = 300; break;
    case WA_RESTORE: a->a = rect_empty(ic) ? shrink(r, 0.9f) : ic; a->b = r; a->ms = 320; break;
    case WA_MIN: a->a = r; a->b = rect_empty(ic) ? shrink(r, 0.1f) : ic; a->ms = 340; break;
    case WA_CLOSE: a->a = r; a->b = shrink(r, 0.92f); a->ms = 170; break;
    default: a->a = from; a->b = r; a->ms = 260; break;
    }
    a->snap = snap_win(w);
    a->last = a->a;
    a->k = kind == WA_OPEN || kind == WA_RESTORE ? 0.25f : 1;
    a->on = 1;
    if (kind != WA_CLOSE && kind != WA_MIN) w->hide = 1;
    busy = 1;
}

static void wan_step(void) {
    for (int i = 0; i < 6; i++) {
        wan_t* a = &wan[i];
        if (!a->on) continue;
        float t = (float)(t_now - a->t0) / a->ms;
        win_t* w = win_by_id(a->id);
        damage(wan_bounds(a->last));
        if (t >= 1 || (a->kind != WA_CLOSE && a->kind != WA_MIN && !w)) {
            a->on = 0;
            plutovg_surface_destroy(a->snap);
            a->snap = NULL;
            if (w) { w->hide = 0; damage(win_bounds(w)); }
            continue;
        }
        busy = 1;
        float e = a->kind == WA_MIN ? ease_io(t) : ease_out(t);
        a->last = lerp_rect(a->a, a->b, e);
        a->k = a->kind == WA_OPEN || a->kind == WA_RESTORE ? 0.25f + 0.75f * ease_out(t * 1.6f)
             : a->kind == WA_MIN ? 1 - 0.8f * e : a->kind == WA_CLOSE ? 1 - e : 1;
        damage(wan_bounds(a->last));
    }
}

static void wan_draw(void) {
    for (int i = 0; i < 6; i++) {
        wan_t* a = &wan[i];
        if (!a->on || !a->snap) continue;
        rect_t c = a->last;
        if (rect_empty(rect_and(wan_bounds(c), clip))) continue;
        shadow_fit((float)c.x, (float)c.y, (float)c.w, (float)c.h, a->w0, a->h0, 14, 30, 90, -20, RGBA(0, 0, 0, P.theme ? 102 : 179), a->k);
        draw_fit(a->snap, (float)c.x, (float)c.y, (float)c.w, (float)c.h, a->k);
    }
}

static void win_minimize(win_t* w) {
    if (w->min) return;
    if (w->app == A_PROGRAM) prog_show_event(w, 0);
    wan_start(w, WA_MIN, R(0, 0, 0, 0));
    w->min = 1;
    damage_all();
}
static void win_zoom(win_t* w) {
    if (w->app == A_PROGRAM && !prog_resizable(w)) return;
    rect_t from = win_rect(w);
    w->max = !w->max;
    wan_start(w, WA_ZOOM, from);
    damage_all();
}

static uint64_t dk_bounce[A_COUNT];   // when an app's dock icon started to bounce

static void lock_now(void);
void open_app(int app) {
    if (app==A_LOCK) { lock_now(); return; }
    int newest = -1;
    if (app == A_PROGRAM) {                  // the dock's icon: the program window used last
        for (int i = 0; i < nwin; i++) if (wins[i].app == A_PROGRAM && (newest < 0 || wins[i].z > wins[newest].z)) newest = i;
        if (newest < 0) return;
    }
    for (int i = newest < 0 ? 0 : newest; i < nwin; i++)
        if (wins[i].app == app) {
            int was_min = wins[i].min;
            wins[i].min = 0;
            raise_win(&wins[i]);
            overlay = OV_NONE;
            if (was_min) wan_start(&wins[i], WA_RESTORE, R(0, 0, 0, 0));
            if (was_min && app == A_PROGRAM) prog_show_event(&wins[i], 1);
            damage_all();
            return;
        }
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
    if (app>=A_MUSIC) { w->x=(SW-w->w)/2; w->y=(SH-54-w->h)/2; }
    if (w->y > SH - w->h - 92) w->y = SH - w->h - 92;
    if (w->y < 38) w->y = 38;
    w->z = ++ztop;
    nwin++;
    if (app == A_FINDER) strcpy(w->path, "/");
#ifdef DESK_HOST
    if (app == A_FINDER && getenv("FINDER_START")) snprintf(w->path, sizeof w->path, "%s", getenv("FINDER_START"));
#endif
    if (app == A_MUSIC) player_init();
    overlay = OV_NONE;
    dk_bounce[app] = P.motion ? 0 : now_ms();
    wan_start(w, WA_OPEN, R(0, 0, 0, 0));
    damage_all();
}

static int prog_gone_now;
static void close_win(int i) {
    // a program's window: the program decides (it hears WM_CLOSE)
    if (wins[i].app == A_PROGRAM && !prog_gone_now) { prog_close(&wins[i]); return; }
    wan_start(&wins[i], WA_CLOSE, R(0, 0, 0, 0));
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
    snprintf(lock_s, sizeof lock_s, "%d:%02d", h % 12 ? h % 12 : 12, mi);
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

enum { MAX_MENU_ITEMS = MAXWIN + 5 }; // four window actions, divider, every open window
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
    case M_FILE:
        ITEM("New note", "Ctrl+N", 0, 0, 13);
        if(f && f->app==A_NOTES) ITEM("Save", "Ctrl+S", 0, 0, 256+PXK_CTRL_S);
        LINE(); ITEM("Open File Explorer", NULL, 0, 0, 10); ITEM("Open Terminal", NULL, 0, 0, 11);
        LINE(); ITEM("Close window", "Ctrl+W", 0, !f, 12); break;
    case M_EDIT: {
        int a=f?f->app:-1, note=a==A_NOTES, calc=a==A_CALC, cal=a==A_CALENDAR;
        if(note || calc) ITEM("Undo","Ctrl+Z",0,0,256+PXK_CTRL_Z);
        if(note) ITEM("Redo","Ctrl+Y",0,0,256+PXK_CTRL_Y);
        if(note || calc) LINE();
        if(note) ITEM("Cut","Ctrl+X",0,0,256+PXK_CTRL_X);
        if(note || cal || calc || a==A_BROWSER) {
            ITEM(calc?"Copy result":cal?"Copy draft":a==A_BROWSER?"Copy address":"Copy","Ctrl+C",0,0,256+PXK_CTRL_C);
            ITEM(a==A_BROWSER?"Paste URL":"Paste","Ctrl+V",0,!*clipboard,256+PXK_CTRL_V);
        }
        if(note) {
            ITEM("Select all","Ctrl+A",0,0,256+PXK_CTRL_A);
            ITEM("Find","Ctrl+F",0,0,256+PXK_CTRL_F);
        }
        if(note || cal) { LINE(); ITEM("EN / 한","Ctrl+Space",0,0,256+PXK_CTRL_SPACE); }
        if(!n) ITEM("Find an app","Ctrl+K",0,0,50);
        break;
    }
    case M_VIEW:
        ITEM(P.theme == 0 ? "Light theme" : "Dark theme", NULL, 0, 0, 20);
        ITEM("Reduce transparency", NULL, P.tone == 2, 0, 21); LINE();
        ITEM("Floating Dock", NULL, P.dock == 0, 0, 22); ITEM("Bottom bar", NULL, P.dock == 1, 0, 23); ITEM("Left Dock", NULL, P.dock == 2, 0, 24);
        break;
    case M_GO: ITEM("Disk", NULL, 0, 0, 30); ITEM("Apps", NULL, 0, 0, 31); ITEM("Homes", NULL, 0, 0, 32); ITEM("Boot (EFI)", NULL, 0, 0, 33); break;
    case M_WINDOW:
        ITEM("Minimize", "Ctrl+M", 0, !f, 40); ITEM(f && f->max ? "Restore" : "Fill screen", NULL, 0, !f, 41);
        ITEM("Left half", NULL, 0, !f, 42); ITEM("Right half", NULL, 0, !f, 43);
        if (nwin) LINE();
        for (int i = 0; i < nwin; i++) ITEM(APPS[wins[i].app].label, NULL, f == &wins[i], 0, 100 + i);
        break;
    case M_HELP: ITEM("Find an app", "Ctrl+K", 0, 0, 50); ITEM("Next window","Ctrl+Tab",0,nwin<2,52); ITEM("Lock screen", NULL, 0, 0, 4); break;
    }
    return n;
}

static void cycle_window(int step) {
    if(!nwin) return;
    win_t* f=front();
    int i=f?(int)(f-wins):step>0?-1:0;
    open_app(wins[(i+step+nwin)%nwin].app);
}
static void start_note(void) {
    open_app(A_NOTES);
    notes_key((char)PXK_CTRL_N);
    damage_all();
}
static void go_place(const char* path) {
    open_app(A_FINDER);
    for (int i = 0; i < nwin; i++) if (wins[i].app == A_FINDER) { snprintf(wins[i].path, sizeof wins[i].path, "%s", path); wins[i].pick[0] = 0; wins[i].look = 0; wins[i].scroll = 0; }
    damage_all();
}

static void menu_act(int a) {
    win_t* f = front();
    int fi = f ? (int)(f - wins) : -1;
    if (a == 1 && f) win_minimize(f);
    else if (a == 2 && f) close_win(fi);
    else if (a == 3) open_app(A_SETTINGS);
    else if (a == 4) lock_now();
    else if (a == 10) open_app(A_FINDER);
    else if (a == 11) open_app(A_TERMINAL);
    else if (a == 12 && f) close_win(fi);
    else if (a == 13) start_note();
    else if (a>=256 && f) { app_key(f,(char)(a-256)); damage(win_body(f)); }
    else if (a == 20) { P.theme = !P.theme; theme_apply(); if (P.wall) wall_build(); prefs_save(); damage_all(); }
    else if (a == 21) { P.tone = P.tone == 2 ? 0 : 2; theme_apply(); wall_build(); prefs_save(); damage_all(); }
    else if (a >= 22 && a <= 24) { P.dock = a - 22; prefs_save(); damage_all(); }
    else if (a == 30) go_place("/");
    else if (a == 31) go_place("/APPS");
    else if (a == 32) go_place("/HOME");
    else if (a == 33) go_place("/EFI");
    else if (a == 40 && f) win_minimize(f);
    else if (a == 41 && f) win_zoom(f);
    else if ((a == 42 || a == 43) && f) {
        int l = dock_rail(), available = SW - l - 6;
        f->max = 0; f->y = 34; f->w = (available - 6) / 2; f->h = SH - dock_foot();
        win_min_size(f);
        if (f->w > available) f->w = available;
        if (f->h > SH - dock_foot()) f->h = SH - dock_foot();
        f->x = a == 42 ? l : SW - 6 - f->w;
        damage_all();
    }
    else if (a == 50) { overlay = OV_SPOT; queryn = search_row = 0; query[0] = 0; damage_all(); }
    else if (a == 52) cycle_window(1);
    else if (a >= 100 && a - 100 < nwin) open_app(wins[a - 100].app);
}

static int status_hover=-1;
static void status_bg(rect_t r,int i,int active) {
    if(active || status_hover==i)
        fill_rrect(r.x,r.y,r.w,r.h,7,with_alpha(T.menubar_text,active?.2f:.13f));
}
static void draw_menubar(void) {
    rect_t bar = R(0, 0, SW, 30);
    if (rect_empty(rect_and(bar, clip))) return;
    col_t tint=P.tone==2?T.surface2:P.high_contrast?T.glass_strong:T.menubar_bg;
    glass_rrect(0, 0, SW, 30, 0, tint);
    line_h(0, 29, SW, T.hairline_soft);
    col_t tc = T.menubar_text;
    float x = 12;
    // ◐: the logo, drawn (the design uses the character U+25D0)
    float lw = 32;
    mbr_logo = R((int)x, 3, (int)lw, 24);
    if (hover_menu == 99) fill_rrect(x, 3, lw, 24, 7, with_alpha(tc,.13f));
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
        const char* label = i == 0 ? (f ? (f->app == A_PROGRAM ? prog_title(f) : APPS[f->app].label) : "Desktop") : MENU_NAMES[list[i]];
        int strong = i == 0;
        int font=strong?F_BOLD:F_REG;
        float w = ceilf(text_w(font,13.5f,label)) + 18;
        if (menu_open == list[i] || hover_menu == i)
            fill_rrect(x,3,w,24,7,with_alpha(tc,menu_open==list[i]?.22f:.13f));
        text(font,13.5f,x+9,7,tc,label);
        mb_hit[mb_n] = R((int)x, 0, (int)w, 30);
        mb_kind[mb_n++] = list[i];
        x += w + 2;
    }
    // right side: the CPU, Control Center, Search, the network, the date and time
    float rx = SW - 12;
    char ds[64];
    snprintf(ds, sizeof ds, "%s   %s", date_short, clock_s);
    float cw = ceilf(text_tnum_w(F_MED, 13, ds, -0.1f)) + 16;
    rx -= cw;
    mbr_clock = R((int)rx, 3, (int)cw, 24);
    status_bg(mbr_clock,0,overlay==OV_NOTIF);
    text_tnum(F_MED, 13, rx + 8, 7, tc, ds, -0.1f);
    rx -= 2 + 31;
    mbr_wifi = R((int)rx, 3, 31, 24);
    status_bg(mbr_wifi,1,0);
    icon("wifi",rx+6.5f,6,18,2.2f,with_alpha(tc,si.net_up?1.f:.55f));
    rx -= 2 + 31;
    mbr_search = R((int)rx, 3, 31, 24);
    status_bg(mbr_search,2,overlay==OV_SPOT);
    icon("search", rx + 7, 6.5f, 17, 2.25f, tc);
    rx -= 2 + 32;
    mbr_ctl = R((int)rx, 3, 32, 24);
    status_bg(mbr_ctl,3,overlay==OV_CONTROL);
    icon("control", rx + 6.5f, 5.5f, 19, 2, tc);
    char pct[8];
    snprintf(pct, sizeof pct, "%d%%", cpu_now());
    float pw2 = ceilf(text_tnum_w(F_REG,12,"100%",0)) + 35;
    rx -= 2 + pw2;
    mbr_cpu = R((int)rx, 3, (int)pw2, 24);
    status_bg(mbr_cpu,4,0);
    icon("cpu", rx + 8, 7.5f, 15, 2, tc);
    text_tnum(F_REG, 12, rx + 8 + 15 + 6, 8, tc, pct, 0);
}

static rect_t menu_rect(int k) {
    mi_t m[MAX_MENU_ITEMS];
    int n = menu_items(k, m), h = 10,w=216;
    for (int i=0;i<n;i++) {
        h+=m[i].label[0]=='-'?11:27;
        float key=m[i].key?text_w(F_MED,12,m[i].key)+25:0;
        int needed=(int)ceilf(text_w(F_REG,13.5f,m[i].label)+key)+46;
        if(needed>w) w=needed;
    }
    int x = menu_x;
    if (x > SW - w - 8) x = SW - w - 8;
    if (x < 6) x = 6;
    return R(x,32,w,h);
}

static int menu_hover = -1;
static void draw_menu(void) {
    if (menu_open < 0) return;
    rect_t r = menu_rect(menu_open);
    shadow(r.x, r.y, r.w, r.h, 11, 24, 60, -16, RGBA(0, 0, 0, P.theme ? 89 : 153));
    glass_rrect(r.x,r.y,r.w,r.h,11,P.tone==2?T.surface2:T.glass_strong);
    hairline_rrect(r.x, r.y, r.w, r.h, 11, T.glass_border);
    mi_t m[MAX_MENU_ITEMS];
    int n = menu_items(menu_open, m);
    float y = r.y + 5;
    for (int i = 0; i < n; i++) {
        if (m[i].label[0] == '-') { line_h(r.x + 9, (int)y + 5, r.w - 18, T.hairline_soft); y += 11; continue; }
        int hov = menu_hover == i && !m[i].off;
        if (hov) fill_rrect(r.x + 5, y, r.w - 10, 27, 7, T.accent);
        col_t c = hov ? HEX(0xFFFFFF) : with_alpha(T.text, m[i].off ? 0.35f : 1);
        if (m[i].on) icon("check", r.x + 5 + 4 + 2, y + 7, 13, 2.6f, c);
        text(F_REG,13.5f,r.x+29,y+5,c,m[i].label);
        if(m[i].key) text_r(F_MED,12,r.x+r.w-14,y+6,with_alpha(c,m[i].off?.32f:hov||P.high_contrast?.95f:.71f),m[i].key);
        y += 27;
    }
}

static int menu_hit(int x, int y) {
    rect_t r = menu_rect(menu_open);
    if (!in_rect(r, x, y)) return -2;
    mi_t m[MAX_MENU_ITEMS];
    int n = menu_items(menu_open, m);
    float yy = r.y + 5;
    for (int i = 0; i < n; i++) {
        float h = m[i].label[0] == '-' ? 11 : 27;
        if (y >= yy && y < yy + h) return m[i].label[0] == '-' || m[i].off ? -1 : i;
        yy += h;
    }
    return -1;
}

// Keep keyboard navigation on the same live command list as mouse input.
static void menu_key(unsigned key) {
    if((key==PXK_LEFT || key==PXK_RIGHT) && mb_n) {
        int i=0;
        while(i<mb_n && mb_kind[i]!=menu_open) i++;
        i=(i+mb_n+(key==PXK_LEFT?-1:1))%mb_n;
        menu_open=mb_kind[i]; menu_x=mb_hit[i].x;
        menu_hover=-1; key=PXK_DOWN; damage_all();
    }
    mi_t items[MAX_MENU_ITEMS];
    int n=menu_items(menu_open,items);
    if(key==PXK_UP || key==PXK_DOWN || key=='\t') {
        int step=key==PXK_UP?-1:1;
        int row=menu_hover<0 && step<0?0:menu_hover;
        for(int i=0;i<n;i++) {
            row=(row+n+step)%n;
            if(!items[row].off && items[row].act) {
                menu_hover=row; damage(menu_rect(menu_open)); break;
            }
        }
    } else if((key=='\n' || key==' ') && menu_hover>=0 && menu_hover<n) {
        mi_t item=items[menu_hover];
        if(item.act && !item.off) {
            menu_open=menu_hover=hover_menu=-1;
            damage_all(); menu_act(item.act);
        }
    }
}

// --- Dock ------------------------------------------------------------------------------------
static const int DOCK_ORDER[] = { A_FINDER, A_BROWSER, A_MUSIC, A_PHOTOS, A_NOTES, A_CALENDAR, A_CALC, A_CLOCK, A_MONITOR, A_TERMINAL, A_SETTINGS };
enum { UTIL_START=8, DOCK_GAP=14 };
static int dock_extra(int i,int n) { return (i>=UTIL_START?DOCK_GAP:0)+(i==n?DOCK_GAP:0); }
static int dock_items(int* out) {
    int n = 0;
    for (unsigned i = 0; i < sizeof DOCK_ORDER/sizeof *DOCK_ORDER; i++) out[n++] = DOCK_ORDER[i];
    for (int i = 0; i < nwin; i++) {           // anything else sits here only while it runs
        int k = wins[i].app, there = 0;
        for (int j = 0; j < n; j++) if (out[j] == k) there = 1;
        if (!there) out[n++] = k;
    }
    return n;
}
static int running(int app) { for (int i = 0; i < nwin; i++) if (wins[i].app == app) return 1; return 0; }

// The dock's layout as drawn now. The bottom dock magnifies like macOS's:
// icons near the pointer grow (most 1.5 times) and push the others aside.
#define DK_MAX (A_COUNT+1)
static float dk_scale[DK_MAX];        // each slot's size now (1 = 50 px)
static float tip_a;                   // the tip's fade
static int tip_i = -1;
static int dk_press = -1;
static uint64_t dk_press_t;
static int dock_mag_on(void) { return P.dock == 0; }

static int rail_step(int n) {
    int limit=(SH-30-60)/(n+1);
    return limit<58?limit:58;
}
static rect_t dock_rect(void) {
    int it[A_COUNT], n = dock_items(it);
    if (P.dock == 1) return R(0, SH - 62, SW, 62);
    if (P.dock == 2) {
        int len = 12 + dock_extra(n,n) + (n + 1) * rail_step(n);
        return R(10, 30 + (SH - 30 - len) / 2, 70, len);
    }
    float len = 24 + n*8 + dock_extra(n,n);
    for (int i = 0; i <= n && i < DK_MAX; i++) len += 50 * (dk_scale[i] > 0 ? dk_scale[i] : 1);
    int l = (int)lroundf(len);
    return R((SW - l) / 2, SH - 9 - 74, l, 74);
}
// the dock without magnification (the pointer's place is measured on it)
static float dock_base_cx(int i, int n) {
    float len = 24 + (n + 1) * 50 + n*8 + dock_extra(n,n);
    return (SW-len)/2 +12 + i*58 + dock_extra(i,n) +25;
}
static rect_t dock_slot(int i, int n) {   // i == n: Launchpad
    rect_t d = dock_rect();
    if (P.dock == 1) {
        int len = n*56 + 50 + dock_extra(n,n);
        return R((SW-len)/2 + i*56 + dock_extra(i,n), d.y+4, 50, 50);
    }
    if (P.dock == 2) {
        int step=rail_step(n), sz=step-8;
        return R(d.x+(70-sz)/2, d.y+10+i*step+dock_extra(i,n),sz,sz);
    }
    float x = d.x + 12 + dock_extra(i,n);
    for (int k = 0; k < i && k < DK_MAX; k++) x += 50 * (dk_scale[k] > 0 ? dk_scale[k] : 1) + 8;
    float sz = 50 * (i < DK_MAX && dk_scale[i] > 0 ? dk_scale[i] : 1);
    return R((int)lroundf(x), (int)lroundf(d.y+60-sz), (int)lroundf(sz), (int)lroundf(sz));
}
static int dock_hit(int x,int y,int n) {
    for(int i=0;i<=n;i++) {
        rect_t s=dock_slot(i,n);
        if(P.dock==2) s.w+=6;
        if(P.dock==1) { s.y-=4; s.h+=4; }
        if(in_rect(s,x,y)) return i;
    }
    return -1;
}
static rect_t dock_icon_of(int app) {
    int it[A_COUNT], n = dock_items(it);
    for (int i = 0; i < n; i++) if (it[i] == app) return dock_slot(i, n);
    return R(0, 0, 0, 0);
}
static rect_t dock_damage(void) { rect_t d = dock_rect(); return R(d.x - 90, d.y - 86, d.w + (P.dock==2?300:180), d.h + 126); }

// once a frame: the sizes toward the pointer, the bounce, the tip
static void dock_step(void) {
    int it[A_COUNT], n = dock_items(it);
    rect_t before = dock_damage();
    int moved = 0;
    int near = !locked && overlay == OV_NONE && menu_open<0 && !drag && dock_mag_on() && mouse_y >= SH - 104
               && mouse_x > dock_base_cx(0, n) - 60 && mouse_x < dock_base_cx(n, n) + 60;
    for (int i = 0; i <= n && i < DK_MAX; i++) {
        float target = 1;
        if (P.dock == 0 && near) {
            float u = fabsf(mouse_x - dock_base_cx(i, n)) / 128.f;
            if (u < 1) target = 1 + 0.2f * (1 + cosf((float)M_PI * u));
        } else if (P.dock != 0 && hover_dock == i) target = 1.06f;
        if (dk_scale[i] <= 0) dk_scale[i] = 1;
        float v = approach(dk_scale[i], target, 45);
        if (v != dk_scale[i]) moved = 1;
        dk_scale[i] = v;
    }
    for (int k = 0; k < A_COUNT; k++)
        if (dk_bounce[k]) {
            if (t_now - dk_bounce[k] > 900) dk_bounce[k] = 0;
            moved = 1;
            busy = 1;
        }
    if (dk_press >= 0 && t_now - dk_press_t > 180) { dk_press = -1; moved = 1; }
    else if (dk_press >= 0) busy = 1;
    if(moved && near) hover_dock=dock_hit(mouse_x,mouse_y,n);
    float ta = approach(tip_a, hover_dock >= 0 && !locked && !overlay && menu_open<0 ? 1 : 0, 55);
    if (ta != tip_a) moved = 1;
    tip_a = ta;
    if (hover_dock >= 0) tip_i = hover_dock;
    if (moved) { damage(before); damage(dock_damage()); }
}

static void dock_icon(int app_or_pad, float x, float y, float sz) {
    float rr = sz * (P.icons == 0 ? 0.24f : P.icons == 1 ? 0.14f : 0.5f);
    if (app_or_pad >= 0) app_icon(app_or_pad, x, y, sz, -1);
    else {
        static const col_t dots[]={HEX(0x39b8ff),HEX(0xff6468),HEX(0xffbf39),
                                   HEX(0x2ed293),HEX(0x8f73fa),HEX(0x28c3ee),
                                   HEX(0xff963d),HEX(0x3983fc),HEX(0xec5b94)};
        grad_rrect(x,y,sz,sz,rr,HEX(0xfefeff),HEX(0xc6ccda),160);
        float g=sz*.182f;
        for(int i=0;i<9;i++)
            fill_rrect(x+sz*(.18f+.23f*(i%3)),y+sz*(.18f+.23f*(i/3)),g,g,g*.29f,dots[i]);
    }
    // a glass edge: light along the top fading out, a little shade at the bottom
    plutovg_gradient_stop_t st[4] = { { 0, { 1, 1, 1, 0.38f } }, { 0.45f, { 1, 1, 1, 0 } }, { 0.6f, { 0, 0, 0, 0 } }, { 1, { 0, 0, 0, 0.22f } } };
    plutovg_canvas_set_linear_gradient(cv, x, y, x, y + sz, PLUTOVG_SPREAD_METHOD_PAD, st, 4, NULL);
    plutovg_canvas_new_path(cv);
    plutovg_canvas_round_rect(cv, x + 0.6f, y + 0.6f, sz - 1.2f, sz - 1.2f, rr - 0.6f, rr - 0.6f);
    plutovg_canvas_set_line_width(cv, 1.2f);
    plutovg_canvas_stroke(cv);
}

static void draw_dock(void) {
    rect_t d = dock_rect();
    if (rect_empty(rect_and(dock_damage(),clip))) return;
    int it[A_COUNT], n = dock_items(it);
    float r = P.dock == 1 ? 0 : 26;
    shadow(d.x,d.y,d.w,d.h,r,7,25,-4,RGBA(0,0,0,P.theme?62:112));
    col_t tint=P.tone==2?T.surface2:P.high_contrast?T.glass_strong:T.dock_bg;
    glass_rrect(d.x,d.y,d.w,d.h,r,tint);
    if (P.tone != 2) {
        grad_rrect(d.x,d.y,d.w,d.h,r,RGBA(255,255,255,P.theme?84:54),RGBA(255,255,255,P.theme?21:12),174);
    }
    hairline_rrect(d.x, d.y, d.w, d.h, r, T.dock_border);
    if (P.dock != 1) {
        clip_push(R(d.x, d.y, d.w, 3));
        stroke_rrect(d.x + 0.5f, d.y + 1, d.w - 1, d.h - 1.5f, r, 1, RGBA(255, 255, 255, P.theme ? 200 : 64));
        clip_pop();
    }
    for (int i = 0; i <= n; i++) {
        rect_t s = dock_slot(i, n);
        float sz = (float)s.w, x = (float)s.x, y = (float)s.y;
        if (P.dock == 2 && dk_scale[i]>1) x+=fminf(6,(dk_scale[i]-1)*100);
        if (P.dock == 1 && dk_scale[i]>1) y-=fminf(4,(dk_scale[i]-1)*67);
        if (i < n && dk_bounce[it[i]]) {
            float t = (t_now - dk_bounce[it[i]]) / 300.f;
            y -= fabsf(sinf((float)M_PI * t)) * 18 * (1 - t / 3) * (t < 3);
        }
        // a soft shadow under the icon
        fill_rrect(x + sz * 0.12f, y + sz * 0.9f, sz * 0.76f, sz * 0.12f, sz * 0.06f, RGBA(0, 0, 0, 40));
        dock_icon(i < n ? it[i] : -1, x, y, sz);
        if (dk_press == i) fill_rrect(x, y, sz, sz, sz * (P.icons == 0 ? 0.24f : P.icons == 1 ? 0.14f : 0.5f), RGBA(0, 0, 0, 80));
        if (i < n && running(it[i])) {
            float cx=P.dock==2?s.x-5.f:s.x+sz/2,cy=P.dock==2?s.y+sz/2:d.y+d.h-(P.dock?4:7);
            int minimized=0;
            for(int j=0;j<nwin;j++) if(wins[j].app==it[i]) minimized=wins[j].min;
            if(minimized) stroke_circle(cx,cy,2.35f,1.25f,T.text);
            else fill_circle(cx,cy,2.35f,T.text);
        }
        if(i==UTIL_START || i==n) {
            rect_t prev=dock_slot(i-1,n);
            col_t divider=with_alpha(T.text,P.high_contrast?.65f:.32f);
            if(P.dock==2) line_h(d.x+14,(prev.y+prev.h+s.y)/2,d.w-28,divider);
            else line_v((prev.x+prev.w+s.x)/2,d.y+(d.h-44)/2,44,divider);
        }
    }
    // the tip over the item under the pointer (it fades in and out)
    if (tip_a > 0.02f && tip_i >= 0 && tip_i <= n) {
        const char* label = tip_i < n ? APPS[it[tip_i]].label : "Launchpad";
        rect_t s = dock_slot(tip_i, n);
        float w = ceilf(text_w(F_MED,13,label))+24, h = 28;
        float tx = s.x + s.w / 2.f - w / 2, ty = s.y - 10 - h - (1 - tip_a) * -6;
        if (P.dock == 2) { tx=d.x+d.w+10; ty=s.y+s.h/2-h/2; }
        plutovg_canvas_save(cv);
        plutovg_canvas_set_opacity(cv, tip_a);
        shadow(tx,ty,w,h,9,4,12,-2,RGBA(0,0,0,(int)(100*tip_a)));
        glass_rrect(tx,ty,w,h,9,P.tone==2?T.surface2:T.glass_strong);
        hairline_rrect(tx, ty, w, h, 8, T.glass_border);
        plutovg_canvas_restore(cv);
        text(F_MED,13,tx+12,ty+6,with_alpha(T.text,tip_a),label);
    }
}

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
    // plain fills keep inside the rounded corners too (the Terminal's dark body)
    round_clip(r, 14);
    if (w->app!=A_MUSIC || P.chrome) {
        fill_rect(R(r.x, r.y, r.w, tb), with_alpha(T.titlebar, focused ? 1 : 0.85f));
        line_h(r.x, r.y + tb - 1, r.w, with_alpha(T.hairline_soft, 0.6f));
    }
    // the app's body (clipped to the rounded window)
    rect_t body = win_body(w);
    clip_push(body);
    app_draw(w, body, focused);
    clip_pop();
    round_clip_off();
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
        if (w->app!=A_MUSIC) text_ls(F_SEMI, 13, r.x + 14 + 52 + 10, r.y + tb / 2.f - 8, with_alpha(T.text, a), w->app == A_PROGRAM ? prog_title(w) : APPS[w->app].label, -0.2f);
    } else {
        text_ls(F_SEMI, 13, r.x + 14 + 4, r.y + tb / 2.f - 8, with_alpha(T.text, a), w->app == A_PROGRAM ? prog_title(w) : APPS[w->app].label, -0.2f);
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
// Search, icon order and click targets all use the same app list.
static int app_results(int* out, int limited) {
    int n=0;
    const int apps[]={ A_FINDER,A_BROWSER,A_MUSIC,A_PHOTOS,A_NOTES,A_CALENDAR,A_CALC,A_CLOCK,
                       A_MONITOR,A_TERMINAL,A_SETTINGS,A_LOCK };
    static const char* aliases[A_COUNT]={
        [A_CLOCK]="timer stopwatch focus", [A_NOTES]="memo", [A_CALENDAR]="tasks todo planner",
        [A_PHOTOS]="images gallery pictures camera", [A_BROWSER]="web", [A_MUSIC]="youtube",
        [A_FINDER]="finder files", [A_SETTINGS]="preferences wallpaper typography fonts"
    };
    char q[64];
    for(int i=0;i<=queryn;i++) q[i]=(query[i]>='A' && query[i]<='Z')?query[i]+32:query[i];
    // Names with a word that starts with the query come first ("lock" finds
    // Lock Screen before Clock), then the other matches.
    for(int pass=0;pass<2;pass++)
    for(unsigned i=0;i<sizeof apps/sizeof *apps;i++) {
        int k=apps[i];
        char l[64]; snprintf(l,sizeof l,"%s",APPS[k].label);
        for(char* p=l;*p;p++) if(*p>='A' && *p<='Z') *p+=32;
        const char* at=queryn?strstr(l,q):l;
        int word=at && (at==l || at[-1]==' ');
        int hit=!queryn || at || (aliases[k] && queryn>=3 && strstr(aliases[k],q));
        if(!hit || (pass==0)!=(word!=0)) continue;
        if(limited && n>=(queryn?10:6)) return n;
        out[n++]=k;
    }
    return n;
}
static int spot_results(int* out) { return app_results(out,1); }
static void launch_result(int app) {
    int settings=-1;
    if (app==A_SETTINGS && queryn>=3) {
        if(!strncasecmp(query,"fonts",queryn)||!strncasecmp(query,"typography",queryn)) settings=7;
        else if(!strncasecmp(query,"wallpaper",queryn)) settings=2;
    }
    queryn=search_row=0; query[0]=0; overlay=OV_NONE;
    if(app>=0)open_app(app);
    if(settings>=0) {
        win_t* w=front();
        if(w && w->app==A_SETTINGS) {
            if(w->sub)app_close(w);
            w->sub=0;w->sel=settings;w->look=0;
        }
    }
    damage_all();
}

static rect_t spot_panel(int n) { return R((SW-588)/2,128,588,76+(n?n*48:52)); }
static rect_t spot_item(rect_t r,int i) { return R(r.x+8,r.y+68+i*48,r.w-16,46); }
static rect_t clear_button(rect_t r) { return R(r.x+r.w-40,r.y+(r.h-28)/2,28,28); }
static void draw_clear(rect_t r) {
    rect_t b=clear_button(r);
    fill_circle(b.x+14,b.y+14,9,with_alpha(T.text,.44f));
    icon("x",b.x+7,b.y+7,14,2.6f,T.surface);
}
static void draw_spotlight(void) {
    int res[A_COUNT], n = spot_results(res);
    rect_t panel=spot_panel(n);
    int w=panel.w,x=panel.x,y=panel.y,h=panel.h;
    shadow(x,y,w,h,22,18,50,-8,RGBA(0,0,0,P.theme?94:158));
    glass_rrect(x,y,w,h,22,P.tone==2||P.high_contrast?T.surface2:T.glass_strong);
    hairline_rrect(x,y,w,h,22,T.glass_border);
    icon("search",x+19,y+18,26,2,T.text);
    if (queryn) {
        draw_clear(R(x,y,w,62));
        clip_push(R(x+54,y+8,w-106,47));
        float tw=text_w_ls(F_REG,22,query,-.4f);
        float ox=x+56-fmaxf(0,tw-(w-114));
        text_ls(F_REG,22,ox,y+17,T.text,query,-.4f);
        fill_rect(R((int)(ox+tw+1), (int)y+19, 2, 26), T.accent);
        clip_pop();
    } else {
        fill_rect(R((int)x + 54, (int)y + 19, 2, 26), T.accent);
        text_ls(F_REG,22,x+58,y+17,T.muted,"Search apps and settings",-.4f);
    }
    line_h(x+18,y+61,w-36,T.hairline);
    if(!n) text_c(F_MED,15,x+w/2,y+85,T.muted,"No matches");
    for (int i = 0; i < n; i++) {
        rect_t row=spot_item(panel,i);
        int iy=row.y;
        if (i == search_row) fill_rrect(row.x,iy,row.w,row.h,13,P.palette?HEX(0x087b6b):HEX(0x086adc));
        col_t c = i == search_row ? HEX(0xFFFFFF) : T.text;
        app_icon(res[i],x+19,iy+5,36,-1);
        text(F_MED,15,x+69,iy+14,c,APPS[res[i]].label);
        const char* kind=res[i]==A_LOCK?"Action":running(res[i])?"Running":"Application";
        text_r(F_REG,12,x+w-23,iy+16,with_alpha(c,P.high_contrast?.97f:.8f),i==search_row?"Enter":kind);
    }
}

static float launch_k=1;
enum { PAD_WIDTH=900, PAD_LEFT=(SW-PAD_WIDTH)/2, PAD_COLS=6 };
static rect_t launch_search(void) { return R(SW/2-194,72,388,48); }
static rect_t launch_widget(int i) { return R(PAD_LEFT+300*i,541,300,132); }
static rect_t launch_tile(int i) { return R(PAD_LEFT+(i%PAD_COLS)*150+5,179+(i/PAD_COLS)*155,140,135); }
static rect_t quick_button(rect_t r) { return R(r.x+r.w-56,r.y+13,36,36); }

static void today_widgets(void) {
    rect_t shelf=R(PAD_LEFT,launch_widget(0).y,PAD_WIDTH,launch_widget(0).h);
    if(rect_empty(rect_and(shelf,clip))) return;
    char note[140],task[140],msg[96],label[160];
    int done=0,total=planner_today(task,sizeof task,&done),num=notes_recent(note,sizeof note);
    int active=timer_length()>0;
    unsigned sec=(unsigned)((timer_left()+999)/1000);
    const col_t tone[]={P.theme?HEX(0xd9264c):HEX(0xff8997),
                        P.theme?HEX(0x906000):HEX(0xffd16b),
                        P.theme?HEX(0x1259bc):HEX(0x80caff)};
    shadow(shelf.x,shelf.y,shelf.w,shelf.h,28,8,26,-5,RGBA(0,0,0,55));
    fill_rrect(shelf.x,shelf.y,shelf.w,shelf.h,28,
        P.tone==2||P.high_contrast?T.surface2:with_alpha(T.surface,P.theme?.78f:.62f));
    hairline_rrect(shelf.x,shelf.y,shelf.w,shelf.h,28,T.glass_border);
    for(int i=0;i<3;i++){
        rect_t r=launch_widget(i),btn=quick_button(r);
        int x=r.x+24,y=r.y+21,hover=in_rect(r,mouse_x,mouse_y);
        col_t accent=tone[i];
        if(i) line_v(r.x,r.y+19,r.h-38,with_alpha(T.text,.19f));
        if(hover) fill_rrect(r.x+5,r.y+5,r.w-10,r.h-10,23,with_alpha(T.text,.081f));
        icon(i==0?"calendar":i==1?"notes":"timer",x,y+1,19,2,accent);
        text(F_SEMI,14,x+27,y+1,accent,i==0?date_short:i==1?"Notes":active?"Timer":"Focus timer");
        fill_circle(btn.x+18,btn.y+18,17,with_alpha(accent,in_rect(btn,mouse_x,mouse_y)?.35f:.14f));
        icon(i==1?"plus":i==2 && !active?"play":"chevron-r",btn.x+8,btn.y+8,20,2,accent);
        if(!i) {
            if(total) snprintf(msg,sizeof msg,"%d of %d done",done,total);
            else strcpy(msg,"No tasks today");
            text_ls(F_SEMI,22,x,y+30,T.text,msg,-.45f);
            text_fit(F_REG,14,*task?task:total?"All tasks completed":"Open Calendar",r.w-48,label,sizeof label);
            text(F_REG,14,x,y+66,with_alpha(T.text,.82f),label);
            if(total) {
                fill_rrect(x,y+94,r.w-48,3,1.5f,with_alpha(accent,.19f));
                if(done) fill_rrect(x,y+94,(r.w-48)*(float)done/total,3,1.5f,accent);
            }
        } else if(i==1) {
            text_fit(F_SEMI,22,*note?note:num?"Untitled":"New note",r.w-48,label,sizeof label);
            text(F_SEMI,22,x,y+30,T.text,label);
            snprintf(msg,sizeof msg,"%d note%s",num,num==1?"":"s");
            text(F_REG,14,x,y+66,with_alpha(T.text,.82f),num?msg:"Start typing in Notes");
        } else {
            if(active) snprintf(msg,sizeof msg,"%02u:%02u",sec/60,sec%60);
            else strcpy(msg,"25:00");
            text_tnum(F_SEMI,27,x,y+27,T.text,msg,-.7f);
            text(F_REG,14,x,y+66,with_alpha(T.text,.82f),active?(sec?"Time remaining":"Timer finished"):"Start a 25-minute timer");
        }
    }
}

static void draw_launcher(void) {
    blit_surface(wall_glass,0,0);
    col_t wash=P.theme?RGBA(244,248,255,P.high_contrast?194:143):RGBA(10,14,27,P.high_contrast?171:111);
    fill_rect(R(0,0,SW,SH),P.tone==2?T.surface:wash);
    rect_t r=launch_search();
    shadow(r.x,r.y,r.w,r.h,24,5,18,-4,RGBA(0,0,0,58));
    fill_rrect(r.x,r.y,r.w,r.h,24,P.tone==2?T.surface2:with_alpha(T.surface,P.high_contrast?.96f:.67f));
    hairline_rrect(r.x,r.y,r.w,r.h,24,T.glass_border);
    icon("search",r.x+17,r.y+13,22,2,T.text);
    float tx=r.x+48,tw=text_w(F_REG,17,query);
    clip_push(R((int)tx,r.y,r.w-93,r.h));
    if(tw>r.w-98)tx-=tw-(r.w-98);
    if(queryn)text(F_REG,17,tx,r.y+13,T.text,query);
    else text(F_REG,17,tx+4,r.y+13,with_alpha(T.text,.8f),"Search apps");
    fill_rect(R((int)(tx+tw),r.y+13,2,22),T.accent);
    clip_pop();
    if(queryn) draw_clear(r);
    else text_r(F_MED,12,r.x+r.w-20,r.y+17,T.muted,"Esc");
    int items[A_COUNT],n=app_results(items,0);
    if(!n) text_c(F_MED,18,SW/2,267,T.text,"No matching apps");
    for(int i=0;i<n;i++){
        rect_t cell=launch_tile(i);
        if(rect_empty(rect_and(cell,clip))) continue;
        int app=items[i],hover=in_rect(cell,mouse_x,mouse_y),chosen=search_row==i && (queryn||search_row>0);
        if(hover || chosen){
            fill_rrect(cell.x,cell.y,cell.w,cell.h,19,with_alpha(T.text,.11f));
            if(chosen) hairline_rrect(cell.x,cell.y,cell.w,cell.h,19,with_alpha(T.text,.38f));
        }
        float sz=(hover && !P.motion?86:80)*(.8f+.2f*ease_back(launch_k));
        int cx=cell.x+cell.w/2;
        app_icon(app,cx-sz/2,cell.y+51-sz/2,sz,-1);
        if(P.theme==0) text_c(F_MED,14,cx,cell.y+103,RGBA(0,0,0,94),APPS[app].label);
        text_c(F_MED,14,cx,cell.y+102,T.text,APPS[app].label);
        if(running(app)) fill_circle(cx,cell.y+126,2.3f,with_alpha(T.text,.85f));
    }
    today_widgets();
}
static int launcher_hit(int x,int y) {
    int items[A_COUNT],n=app_results(items,0);
    for(int i=0;i<n;i++)if(in_rect(launch_tile(i),x,y))return items[i];
    return -1;
}
static int widget_hit(int x,int y) {
    for(int i=0;i<3;i++) {
        rect_t r=launch_widget(i);
        if(!in_rect(r,x,y)) continue;
        overlay=OV_NONE; queryn=search_row=0; query[0]=0;
        if(!i) { open_app(A_CALENDAR); planner_key((char)PXK_HOME); }
        else if(i==1) {
            if(in_rect(quick_button(r),x,y)) start_note();
            else open_app(A_NOTES);
        } else {
            if(!timer_length()) clock_start_timer(25*60);
            open_app(A_CLOCK); clock_key('t');
        }
        damage_all();
        return 1;
    }
    return 0;
}
static rect_t cc_rect(void) { return R(SW - 10 - 320, 36, 320, 12 + 104 + 10 + 46 + 10 + 46 + 10 + 70 + 12); }
static rect_t cc_bright_track, cc_volume_track, cc_music;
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
    icon(P.volume?"volume":"volume-x",tx+14,y3+14,18,2,T.muted);
    cc_volume_track=R((int)trx,(int)y3+20,(int)trw,6);
    if (player_available()) {
        float v=P.volume/100.f;
        fill_rrect(trx,y3+20,trw,6,3,T.track);
        fill_rrect(trx,y3+20,trw*v,6,3,T.accent);
        fill_circle(trx+trw*v,y3+23,9,HEX(0xffffff));
    } else text(F_REG,13,trx,y3+15,T.muted,"No audio output");
    float y4 = y3 + 46 + 10;
    cc_tile(tx, y4, fw, 70);
    cc_music=R((int)tx,(int)y4,(int)fw,70);
    app_icon(A_MUSIC,tx+14,y4+14,42,10);
    char song[128];
    text_fit(F_SEMI,13.5f,*player_title()?player_title():"Music",fw-124,song,sizeof song);
    text(F_SEMI,13.5f,tx+69,y4+18,T.text,song);
    text(F_REG,12,tx+69,y4+36,T.muted,player_playing()?"Playing":"Open Music");
    icon(player_playing()?"pause":"play",tx+fw-43,y4+23,24,2,T.text);
}

// Notification Center (stage 70): widgets that float over the desktop, like
// macOS's, instead of a panel down the whole side with nothing in its lower half
static float notif_cpu_y(void) { return 30 + 16 + 18 + 56 + 8 + 18 + 18 + 14; }
static float notif_sys_y(void) { return notif_cpu_y() + 104 + 14; }
static float notif_list_y(void) { return notif_sys_y() + 112 + 14; }
static void ntile(float x, float y, float w, float h) {
    shadow(x, y, w, h, 16, 10, 30, -6, RGBA(0, 0, 0, P.theme ? 40 : 90));
    glass_rrect(x, y, w, h, 16, T.glass_strong);
    hairline_rrect(x, y, w, h, 16, T.glass_border);
}
static void meter(float x, float y, float w, float k, col_t c) {
    fill_rrect(x, y, w, 6, 3, T.track);
    if (k > 0.01f) fill_rrect(x, y, w * (k > 1 ? 1 : k), 6, 3, c);
}
static void fmt_bytes(uint64_t b, char* out, int cap) {
    if (b >= (1ull << 30)) snprintf(out, (size_t)cap, "%.1f GB", b / 1073741824.0);
    else snprintf(out, (size_t)cap, "%llu MB", (unsigned long long)(b >> 20));
}
static void draw_notif(void) {
    rect_t r = R(SW - 340, 30, 340, SH - 30);
    float x = r.x + 14, w = r.w - 28, y = r.y + 16;
    ntile(x, y, w, 18 + 56 + 8 + 18 + 18);
    text_tnum(F_DISP, 52, x + w / 2 - text_tnum_w(F_DISP, 52, clock_s, -1.5f) / 2, y + 14, T.text, clock_s, -1.5f);
    text_c(F_REG, 14, x + w / 2, y + 18 + 56 + 8, T.muted, date_long);
    y = notif_cpu_y();
    float hw = (w - 12) / 2;
    ntile(x, y, hw, 104);
    int yy, mo, d, wd, hh, mi;
    local_time(&yy, &mo, &d, &wd, &hh, &mi);
    char wds[8], ds[8];
    snprintf(wds, sizeof wds, "%.3s", WD[wd]);
    for (char* p = wds; *p; p++) if (*p >= 'a') *p -= 32;
    snprintf(ds, sizeof ds, "%d", d);
    text(F_SEMI, 12, x + 16, y + 16, T.muted, wds);
    text(F_SEMI, 34, x + 16, y + 32, T.accent, ds);
    text(F_REG, 12.5f, x + 16, y + 76, T.text, MO[mo]);
    ntile(x + hw + 12, y, hw, 104);
    text(F_SEMI, 12, x + hw + 12 + 16, y + 16, T.muted, "CPU");
    icon("cpu", x + hw + 12 + 16, y + 40, 20, 2, HEX(0x34d27b));
    char pct[8];
    snprintf(pct, sizeof pct, "%d%%", cpu_now());
    text_tnum(F_SEMI, 22, x + hw + 12 + 16 + 26, y + 36, T.text, pct, 0);
    char sub[40];
    px_desk_proc_t pl[32];
    snprintf(sub, sizeof sub, "%u cores \xC2\xB7 %d programs", si.online, sys_procs(pl, 32));
    text(F_REG, 12, x + hw + 12 + 16, y + 76, T.muted, sub);
    // the system: memory, the network, how long it has run
    y = notif_sys_y();
    ntile(x, y, w, 112);
    char a[24], b2[24], line[64];
    uint64_t used = si.mem_total > si.mem_free ? si.mem_total - si.mem_free : 0;
    fmt_bytes(used, a, sizeof a);
    fmt_bytes(si.mem_total, b2, sizeof b2);
    text(F_SEMI, 12, x + 16, y + 14, T.muted, "MEMORY");
    snprintf(line, sizeof line, "%s of %s", a, b2);
    text_r(F_REG, 12, x + w - 16, y + 14, T.text, line);
    meter(x + 16, y + 34, w - 32, si.mem_total ? (float)used / si.mem_total : 0, T.accent);
    text(F_SEMI, 12, x + 16, y + 52, T.muted, "NETWORK");
    if (si.net_up) snprintf(line, sizeof line, "%u.%u.%u.%u", si.ip >> 24, (si.ip >> 16) & 255, (si.ip >> 8) & 255, si.ip & 255);
    else snprintf(line, sizeof line, "Not connected");
    text_r(F_REG, 12, x + w - 16, y + 52, si.net_up ? T.text : T.muted, line);
    uint64_t up = si.uptime_ms / 1000;
    text(F_SEMI, 12, x + 16, y + 80, T.muted, "RUNNING FOR");
    snprintf(line, sizeof line, "%llu:%02llu:%02llu", (unsigned long long)(up / 3600), (unsigned long long)(up / 60 % 60), (unsigned long long)(up % 60));
    text_tnum(F_REG, 12, x + w - 16 - text_tnum_w(F_REG, 12, line, 0), y + 80, T.text, line, 0);
    y = notif_list_y();
    col_t hc = P.wall && P.theme ? T.text : with_alpha(HEX(0xFFFFFF), 0.9f);
    if (!nnotes) {   // an empty list as a quiet tile of its own (stage 80)
        ntile(x, y, w, 52);
        fill_rrect(x + 14, y + 12, 28, 28, 8, with_alpha(HEX(0xff6b6b), 0.2f));
        icon("bell", x + 20, y + 18, 16, 2, HEX(0xff6b6b));
        text(F_SEMI, 13, x + 52, y + 10, T.text, "No notifications");
        text(F_REG, 11.5f, x + 52, y + 28, T.muted, P.focus ? "Focus is on: they wait quietly." : "New ones show here and in the island.");
    }
    if (nnotes) text(F_SEMI, 12.5f, x + 6, y + 2, hc, "Notifications");
    if (nnotes) text_r(F_SEMI, 12.5f, x + w - 6, y + 2, T.accent, "Clear");
    y += 30;
    for (int i = 0; i < nnotes && y < SH - 80; i++) {
        ntile(x, y, w, 64);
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

// The lock screen (stage 70): first the big glass clock over the photo, like
// iOS 26 and 27; a click or a key brings the password up, and the clock
// shrinks to the top. After 15 s with nothing typed, the clock comes back.
static float lk_e, lk_target;          // 0: the clock, 1: the password
static uint64_t lk_active;
static float par_x, par_y;             // the pointer's pull on the picture, -1..1
static int par_drawn[4];
static lock_clock_t lclk;
static int lock_slow;                  // a full lock frame took too long here: no parallax
static int lk_made_now;                // this frame made the clock (it is slow once)
static char lclk_s[16];
static int lclk_wall = -1, lclk_mode = -1;
// the curtain: a picture of the last frame that moves away (unlock) or fades (lock)
static plutovg_surface_t* cur_snap;
static uint64_t cur_t0;
static int cur_kind;                   // 1 unlock: up and away, 2 lock: fade

static float lk_top(void) { return P.lockclk ? 92 : 98; }
static float lk_small(void) { return P.lockclk ? 0.85f : 0.40f; }
static lock_clock_t lclk_sm;           // the small clock (with the password), made at its own size
static int lclk_face = -1;           // the face it was made in
static void lock_clock_fresh(void) {
    if (lclk.surf && !strcmp(lclk_s, lock_s) && lclk_wall == wall_ver && lclk_mode == P.lockclk && lclk_face == P.lockface) return;
    lock_clock_free(&lclk);
    lock_clock_free(&lclk_sm);
    lk_made_now = 1;
    // the photo's subject may cover a little of the clock, never so much that
    // a digit is hard to read: the clock gets smaller until it covers 5% at most
    const lock_face_t* fc = lock_face();
    float size = P.lockclk ? fc->size * 0.4f : fc->size;
    for (int k = 0; k < 6; k++) {
        lclk = lock_clock_make(lock_s, size, 1.0f, SW / 2.f, lk_top());
#ifdef DESK_HOST
        fprintf(stderr, "lock clock %.0f px covers %.3f\n", size, lclk.cover);
#endif
        if (P.lockclk || lclk.cover <= 0.05f || k == 5) break;
        lock_clock_free(&lclk);
        size *= 0.92f;
    }
    lclk_sm = lock_clock_make(lock_s, size * lk_small(), 1.0f, SW / 2.f, lk_top());
    snprintf(lclk_s, sizeof lclk_s, "%s", lock_s);
    lclk_wall = wall_ver;
    lclk_mode = P.lockclk;
    lclk_face = P.lockface;
}
static void lock_shifts(int* o) {
    float k = lock_slow ? 0 : 1 - lk_e;
    o[0] = (int)lroundf(par_x * 5 * k); o[1] = (int)lroundf(par_y * 3 * k);       // the picture
    o[2] = (int)lroundf(-par_x * 7 * k); o[3] = (int)lroundf(-par_y * 4 * k);     // the clock
}
// where the password group sits (it rises in with lk_e)
static float lk_group_y(void) { return SH - 80 - (76 + 16 + 21 + 16 + 42 + 16 + 4 + 17) + (1 - ease_out(lk_e)) * 40; }

static void live_row_draw(float cy, float a);
static float live_row_y(void);
static void lock_island(void);
static void lock_player_draw(float a);
static int lock_player_click(int x, int y);
static int lock_has_island(void);
static rect_t lkp_rect(void);
static void draw_lock(void) {
    lock_clock_fresh();
    int o[4];
    lock_shifts(o);
    float e = ease_out(lk_e), sc = 1 - (1 - lk_small()) * e;
    float cdx = (float)o[2], cdy = (float)o[3];
    // settled with the password: the small clock drawn at its own size (sharp)
    const lock_clock_t* ck = lk_e > 0.995f && lclk_sm.surf ? &lclk_sm : &lclk;
    if (ck == &lclk_sm) sc = 1;
    lock_scene((float)o[0], (float)o[1], ck, cdx, cdy, sc, 1);
    if (lk_e > 0.004f) {
        lock_veil(e, 0.26f * e);
        lock_clock_draw(ck, cdx, cdy, sc, clamp01(e * 2.5f));
    }
    col_t w = HEX(0xFFFFFF);
    // the top: the island when something is live (stage 76), a small padlock, the date over the clock
    if (lock_has_island()) {
        lock_island();
        icon("lock", SW / 2.f - 7, 36, 14, 2, with_alpha(w, 0.85f));
    } else {
        icon("lock", SW / 2.f - 7, 22, 14, 2, with_alpha(w, 0.85f));
    }
    float dy = lk_top() - 44 + cdy;
    {
        const lock_face_t* fc = lock_face();   // the date in the clock's face when it is a serif
        if (fc->date > 0) text_c(F_CLOCK, fc->date, SW / 2.f + cdx, dy, with_alpha(w, 0.95f), date_long);
        else text_c(F_SEMI, 21, SW / 2.f + cdx, dy, with_alpha(w, 0.95f), date_long);
    }
    if (P.lockrow) live_row_draw(live_row_y() + cdy, 1 - clamp01(lk_e * 3));
    lock_player_draw(1 - clamp01(lk_e * 3));
    // the hint, with light running along it (like the old slide to unlock)
    if (lk_e < 0.98f) {
        float ha = 1 - clamp01(lk_e * 3);
        const char* hint = si.users ? "Click or press a key to unlock" : "Click or press Enter to unlock";
        float hw = text_w(F_MED, 14, hint), hx = SW / 2.f - hw / 2, hy = SH - 66;
        text(F_MED, 14, hx, hy, with_alpha(w, 0.55f * ha), hint);
        float ph = (float)((t_now % 3600) / 2400.0);
        if (ph < 1 && !P.motion) {
            float bx = hx - 70 + ph * (hw + 140);
            for (int k = 0; k < 3; k++) {
                float bw = 90 - k * 28;
                clip_push(R((int)(bx - bw / 2), (int)hy - 4, (int)bw, 26));
                text(F_MED, 14, hx, hy, with_alpha(w, 0.22f * ha), hint);
                clip_pop();
            }
        }
    }
    if (lk_e < 0.02f) return;
    // the bottom: who, the password, the hint
    float ga = e;
    float by = lk_group_y();
    shadow(SW / 2.f - 38, by, 76, 76, 38, 8, 30, 0, RGBA(0, 0, 0, (int)(77 * ga)));
    plutovg_canvas_save(cv);
    plutovg_canvas_set_opacity(cv, ga);
    grad_rrect(SW / 2.f - 38, by, 76, 76, 38, HEX(0x7c5cff), HEX(0x2997ff), 160);
    plutovg_canvas_restore(cv);
    icon("user", SW / 2.f - 19, by + 19, 38, 2, with_alpha(w, ga));
    text_c(F_SEMI, 17, SW / 2.f, by + 76 + 16, with_alpha(w, ga), lock_name());
    float fy = by + 76 + 16 + 21 + 16, fw = 18 + 180 + 8 + 34 + 4, fx = (SW - fw) / 2 + (lock_bad ? (float)((lock_bad % 2) ? 8 : -8) : 0);
    plutovg_canvas_save(cv);
    plutovg_canvas_set_opacity(cv, ga);
    glass_rrect(fx, fy, fw, 42, 21, RGBA(255, 255, 255, 46));
    hairline_rrect(fx, fy, fw, 42, 21, RGBA(255, 255, 255, 77));
    plutovg_canvas_restore(cv);
    if (pwn) {
        for (int i = 0; i < pwn && i < 22; i++) fill_circle(fx + 18 + 4 + i * 9, fy + 21, 3.2f, with_alpha(w, ga));
    } else {
        const char* ph = lock_wait ? "Checking\xE2\x80\xA6" : !si.users ? "No password set" : lock_bad ? "Wrong password" : "Enter Password";
        text(F_REG, 14, fx + 18, fy + 12, with_alpha(w, 0.7f * ga), ph);
    }
    fill_circle(fx + fw - 4 - 17, fy + 21, 17, RGBA(255, 255, 255, (int)(64 * ga)));
    icon("chevron-r", fx + fw - 4 - 17 - 9, fy + 12, 18, 2, with_alpha(w, ga));
    text_c(F_REG, 13.5f, SW / 2.f, fy + 42 + 16 + 4, with_alpha(w, 0.7f * ga),
           si.users ? "Type your password and press Enter" : "Press Enter or click anywhere to unlock");
}

static void curtain(int kind) {
    if (P.motion) return;
    if (cur_snap) plutovg_surface_destroy(cur_snap);
    cur_snap = snap_rect(R(0, 0, SW, SH), 0);
    cur_t0 = now_ms();
    cur_kind = kind;
    busy = 1;
}
static void draw_curtain(void) {
    if (!cur_snap) return;
    float t = (float)(t_now - cur_t0) / (cur_kind == 1 ? 420 : 260);
    if (cur_kind == 1) {
        float e = ease_io(t);
        draw_fit(cur_snap, 0, -SH * e, SW, SH, 1 - e * 0.5f);
    } else {
        draw_fit(cur_snap, 0, 0, SW, SH, 1 - ease_out(t));
    }
}

static void lock_step(void) {
    if (cur_snap) {
        damage_all();
        busy = 1;
        if (t_now - cur_t0 > (uint64_t)(cur_kind == 1 ? 420 : 260)) { plutovg_surface_destroy(cur_snap); cur_snap = NULL; }
    }
    if (!locked) return;
    // the password field shakes: a step every 45 ms
    static uint64_t shake_t;
    if (lock_bad && lock_bad < 6 && !lock_wait) { if (t_now - shake_t >= 45) { shake_t = t_now; lock_bad++; damage(R(0, SH / 2, SW, SH / 2)); } busy = 1; }
    if (lk_target > 0 && !pwn && !lock_wait && t_now - lk_active > 15000) lk_target = 0;
    float e = approach(lk_e, lk_target, 70);
    if (e != lk_e) { lk_e = e; damage_all(); }
    float tx = lk_target > 0 ? par_x : (mouse_x - SW / 2.f) / (SW / 2.f), ty = lk_target > 0 ? par_y : (mouse_y - SH / 2.f) / (SH / 2.f);
    par_x = approach(par_x, tx, 140);
    par_y = approach(par_y, ty, 140);
    int o[4];
    lock_shifts(o);
    if (memcmp(o, par_drawn, sizeof o)) { memcpy(par_drawn, o, sizeof o); damage_all(); }
    // the light along the hint: 30 frames a second while it runs
    static uint64_t last_shine;
    if (lk_e < 0.5f && !P.motion && t_now % 3600 < 2500) {
        busy = 1;
        if (t_now - last_shine >= 33) { last_shine = t_now; damage(R(SW / 2 - 200, SH - 72, 400, 32)); }
    }
}
static void lock_wake(void) {
    lk_active = now_ms();
    if (lk_target < 1) { lk_target = 1; busy = 1; }
}

static void unlock(void) {
    curtain(1);
    lk_target = lk_e = 0;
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
    desk_copy("",0);
    overlay = OV_NONE;
    menu_open = -1;
    if (si.users && !si.locked) sys_type("logout\n", 7);
    if (!locked) curtain(2);
    lk_target = lk_e = 0;
    locked = 1;
    lock_bad = 0;
    damage_all();
}

// --- The frame ------------------------------------------------------------------------------
static uint32_t* scr;             // what the screen shows: the frame and the cursor
static rect_t cur_r;

// overlays, menus and the toast fade in
static int ov_prev = -1, menu_prev = -1, toast_prev = -1;
static uint64_t ov_t0, menu_t0, toast_t0;
static float ov_k = 1, menu_k = 1, toast_k = 1;
static rect_t ov_area(int ov) {
    if (ov == OV_CONTROL) { rect_t r = cc_rect(); return R(r.x - 70, r.y - 40, r.w + 140, r.h + 130); }
    if (ov == OV_NOTIF) return R(SW - 340, 30, 340, SH - 30);
    if (ov == OV_SPOT) { rect_t r=spot_panel(10); return R(r.x-70,r.y-40,r.w+140,r.h+125); }
    if (ov == OV_LAUNCH) return R(0, 0, SW, SH);
    return R(0, 0, 0, 0);
}
static void fade_step(void) {
    if (overlay != ov_prev) { if (overlay != OV_NONE) ov_t0 = t_now; ov_prev = overlay; }
    if (menu_open != menu_prev) { if (menu_open >= 0) menu_t0 = t_now; menu_prev = menu_open; }
    if (toast != toast_prev) { if (toast >= 0) toast_t0 = t_now; toast_prev = toast; }
    ov_k = ease_out((float)(t_now - ov_t0) / dur(overlay == OV_LAUNCH ? 220 : 160));
    menu_k = ease_out((float)(t_now - menu_t0) / dur(120));
    toast_k = ease_out((float)(t_now - toast_t0) / dur(240));
    if (overlay != OV_NONE && ov_k < 1) { busy = 1; damage(ov_area(overlay)); }
    if (menu_open >= 0 && menu_k < 1) { rect_t r = menu_rect(menu_open); busy = 1; damage(R(r.x - 70, r.y - 40, r.w + 140, r.h + 130)); }
    if (toast >= 0 && toast_k < 1) { busy = 1; damage(R(SW - 340 - 60, 0, 400, 200)); }
}
static void faded(void (*fn)(void), rect_t area, float k) {
    if (k >= 1) { fn(); return; }
    uint32_t* kept = keep_rect(area);
    fn();
    fade_from(kept, area, k);
}
static void draw_launcher_in(void) { launch_k = ov_k; draw_launcher(); }

uint32_t frame_us;            // the last frame's drawing time (System Monitor shows it)
// --- The island (stage 71) -----------------------------------------------------------------
// A black island at the top middle of the screen with what is going on: a
// program that is running, a program's question waiting in Terminal, the
// network busy, and the island's own timer. Everything in it is the kernel's
// own numbers, read once a second with the rest. With nothing live it is drawn
// once and costs nothing; it opens while the pointer is on it or on a click,
// and a click on a row opens that row's app. The lock screen shows the same
// things in a row under the clock.
enum { LV_TIMER, LV_ASK, LV_PROG, LV_NET, LV_MUSIC, LV_DONE, LV_NOTE, LV_COPY };
typedef struct { int kind, app; char title[48], sub[96], val[24]; float prog; } live_t;
#define NLIVE 6
static live_t lv[NLIVE];
static int nlv, lv_progs;               // rows; programs of the user's running
static char lv_sig[512];                // what the rows said last time
static uint64_t tm_end, tm_len, tm_done;   // the timer: when it ends, how long, when it rang
static float isl_k, isl_kt;             // open: now, where it is going
static int isl_mode, ball_mode;         // light or dark glass (stage 78)
static int shelf_off, shelf_pend = -1;   // the shelf's first tile shown; a tile pressed (stage 78)
static uint64_t net_pk, net_t;          // packets so far, when read
static unsigned net_rate;               // packets a second
static struct { int pid; uint64_t seen; char name[16]; } pseen[16];
// stage 76: a program of the user's that ended (shown ten seconds with how long it ran),
// a notice (five seconds), and the music's level, a tenth of a second at a time
static struct { char name[16]; uint64_t ran, at; } done_ev;
static struct { int app; char title[48], body[96]; uint64_t at; } note_ev;
static float lvl_hist[6];
static uint64_t lvl_t;
static int npseen;
#define NHIT (NLIVE + 12)
static rect_t isl_hit[NHIT];            // the rows, then the timer's and the player's buttons
static int isl_hit_act[NHIT], nisl_hit;
static const int TM_MIN[4] = { 1, 5, 15, 25 };

// the kernel's own programs and the desktop: not news
static int sys_prog(const char* n) {
    static const char* S[] = { "desktop.elf", "desktop", "shell", "netd", "init", "idle", "console", "kernel", "logind" };
    for (unsigned i = 0; i < sizeof S / sizeof S[0]; i++) if (!strcasecmp(n, S[i])) return 1;
    return 0;
}
static void fmt_dur(uint64_t ms, char* out, int cap) {
    uint64_t s = ms / 1000;
    if (s >= 3600) snprintf(out, (size_t)cap, "%llu:%02llu:%02llu", (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60), (unsigned long long)(s % 60));
    else snprintf(out, (size_t)cap, "%llu:%02llu", (unsigned long long)(s / 60), (unsigned long long)(s % 60));
}
// the rows, from the numbers read just now; 1 when they changed
static int live_poll(void) {
    uint64_t t = now_ms();
    nlv = 0;
    if (note_ev.at && t - note_ev.at < 5000) {
        live_t* l = &lv[nlv++];
        memset(l, 0, sizeof *l);
        l->kind = LV_NOTE; l->app = note_ev.app;
        snprintf(l->title, sizeof l->title, "%s", note_ev.title);
        snprintf(l->sub, sizeof l->sub, "%s", note_ev.body);
    }
    if (player_active()) {
        live_t* l=&lv[nlv++];
        memset(l,0,sizeof *l);
        l->kind=LV_MUSIC; l->app=A_MUSIC;
        // "Artist - Title" (the usual file name) as the title and the artist under it
        const char* name = player_title();
        const char* dash = strstr(name, " - ");
        if (dash) {
            snprintf(l->title, sizeof l->title, "%s", dash + 3);
            snprintf(l->sub, sizeof l->sub, "%.*s", (int)(dash - name), name);
        } else {
            snprintf(l->title, sizeof l->title, "%s", name);
            snprintf(l->sub, sizeof l->sub, "Music");
        }
        char* dot = strrchr(l->title, '.');
        if (dot && (!strcasecmp(dot, ".mp3") || !strcasecmp(dot, ".wav"))) *dot = 0;
        unsigned at = player_seconds(), len = player_length();
        snprintf(l->val, sizeof l->val, "%s", player_playing() ? "" : "Paused");
        l->prog = len ? (float)at / (float)len : 0;
    }
    const copy_info_t* cp = copy_info();
    if (cp->active && nlv < NLIVE) {   // when it is done, the notice says so
        live_t* l = &lv[nlv++];
        memset(l, 0, sizeof *l);
        l->kind = LV_COPY; l->app = A_FINDER;
        char a[24], b[24];
        fmt_size(cp->done, a, sizeof a);
        fmt_size(cp->total, b, sizeof b);
        if (cp->active) {
            if (cp->items == 1) snprintf(l->title, sizeof l->title, "Copying %s", cp->name);
            else snprintf(l->title, sizeof l->title, "Copying %d items", cp->items);
            char r[24];
            fmt_size(cp->rate, r, sizeof r);
            snprintf(l->sub, sizeof l->sub, "%s of %s to %s, %s/s", a, b, cp->dest, r);
            snprintf(l->val, sizeof l->val, "%d%%", cp->total ? (int)(cp->done * 100 / cp->total) : 0);
            l->prog = cp->total ? (float)((double)cp->done / (double)cp->total) : 0;
        } else {
            snprintf(l->title, sizeof l->title, "Copied to %s", cp->dest);
            snprintf(l->sub, sizeof l->sub, "%s, %d %s", b, cp->files, cp->files == 1 ? "file" : "files");
            snprintf(l->val, sizeof l->val, "Done");
            l->prog = 1;
        }
    }
    if (done_ev.at && t - done_ev.at < 10000 && nlv < NLIVE) {
        live_t* l = &lv[nlv++];
        memset(l, 0, sizeof *l);
        l->kind = LV_DONE; l->app = A_TERMINAL;
        snprintf(l->title, sizeof l->title, "%s finished", done_ev.name);
        char d[24];
        fmt_dur(done_ev.ran, d, sizeof d);
        snprintf(l->sub, sizeof l->sub, "It ran for %s", d);
        snprintf(l->val, sizeof l->val, "%s", d);
    }
    if (tm_end && nlv < NLIVE) {
        live_t* l = &lv[nlv++];
        memset(l, 0, sizeof *l);
        l->kind = LV_TIMER; l->app = A_CLOCK;
        if (t >= tm_end) {
            if (!tm_done) { tm_done = t; notify(A_CLOCK, "Timer", "Your timer is done."); }
            snprintf(l->title, sizeof l->title, "Timer done");
            snprintf(l->sub, sizeof l->sub, "Click to put it away");
            snprintf(l->val, sizeof l->val, "0:00");
            l->prog = 1;
        } else {
            snprintf(l->title, sizeof l->title, "Timer");
            fmt_dur(tm_len, l->sub, sizeof l->sub);
            strncat(l->sub, " in all", sizeof l->sub - strlen(l->sub) - 1);
            fmt_dur(tm_end - t + 999, l->val, sizeof l->val);
            l->prog = 1 - (float)(tm_end - t) / (float)tm_len;
        }
    }
    if (si.asking && nlv < NLIVE) {
        live_t* l = &lv[nlv++];
        memset(l, 0, sizeof *l);
        l->kind = LV_ASK; l->app = A_TERMINAL;
        snprintf(l->title, sizeof l->title, "A program is asking");
        snprintf(l->sub, sizeof l->sub, "Answer it in Terminal with y or n");
        snprintf(l->val, sizeof l->val, "Open");
    }
    px_desk_proc_t pl[32];
    int np = sys_procs(pl, 32), best = -1, nmine = 0;
    int keep[16], nkeep = 0;
    for (int i = 0; i < np; i++) {
        pl[i].name[15] = 0;
        if (sys_prog(pl[i].name)) continue;
        // a program's threads carry its name: count it once
        int dup = 0;
        for (int q = 0; q < i; q++) if (!sys_prog(pl[q].name) && !strcmp(pl[q].name, pl[i].name)) dup = 1;
        if (!dup) nmine++;
        int k = -1;
        for (int j = 0; j < npseen; j++) if (pseen[j].pid == pl[i].pid) k = j;
        if (k < 0 && npseen < 16) { k = npseen++; pseen[k].pid = pl[i].pid; pseen[k].seen = t; snprintf(pseen[k].name, sizeof pseen[k].name, "%s", pl[i].name); }
        if (k >= 0 && nkeep < 16) keep[nkeep++] = k;
        if (best < 0 || pl[i].usage > pl[best].usage) best = i;
    }
    // forget the programs that ended
    for (int j = 0; j < npseen; j++) {
        int alive = 0;
        for (int q = 0; q < nkeep; q++) if (keep[q] == j) alive = 1;
        if (!alive) {
            // the last of a program's threads to go, after two seconds or more: it finished
            int more = 0;
            for (int q = 0; q < nkeep; q++) if (!strcmp(pseen[keep[q]].name, pseen[j].name) && keep[q] != j) more = 1;
            if (!more && t - pseen[j].seen >= 2000 && !(done_ev.at && t - done_ev.at < 1500 && !strcmp(done_ev.name, pseen[j].name))) {
                snprintf(done_ev.name, sizeof done_ev.name, "%s", pseen[j].name);
                done_ev.ran = t - pseen[j].seen;
                done_ev.at = t;
            }
            // keep[] holds indexes: the one moved down into j is renumbered
            for (int q = 0; q < nkeep; q++) if (keep[q] == npseen - 1) keep[q] = j;
            pseen[j] = pseen[--npseen]; j--;
        }
    }
    lv_progs = nmine;
    if (best >= 0 && nlv < NLIVE) {
        live_t* l = &lv[nlv++];
        memset(l, 0, sizeof *l);
        l->kind = LV_PROG; l->app = A_TERMINAL;
        uint64_t since = t;
        for (int j = 0; j < npseen; j++) if (pseen[j].pid == pl[best].pid) since = pseen[j].seen;
        if (nmine > 1) snprintf(l->title, sizeof l->title, "%s +%d", pl[best].name, nmine - 1);
        else snprintf(l->title, sizeof l->title, "%s", pl[best].name);
        // what the console is writing now (the program's own words)
        char line[160];
        sys_cur_line(line, sizeof line);
        const char* s = line;
        while (*s == ' ') s++;
        if (*s) snprintf(l->sub, sizeof l->sub, "%s", s);
        else snprintf(l->sub, sizeof l->sub, "%s, %u%% of a core", pl[best].state == 1 ? "Running" : "Waiting", pl[best].usage);
        fmt_dur(t - since, l->val, sizeof l->val);
        l->prog = pl[best].usage / 100.f;
    }
    uint64_t pk = si.rx + si.tx;
    if (net_t && t > net_t) net_rate = (unsigned)((pk - net_pk) * 1000 / (t - net_t));
    net_pk = pk; net_t = t;
    if (si.net_up && net_rate >= 20 && nlv < NLIVE) {
        live_t* l = &lv[nlv++];
        memset(l, 0, sizeof *l);
        l->kind = LV_NET; l->app = A_MONITOR;
        snprintf(l->title, sizeof l->title, "Network");
        snprintf(l->sub, sizeof l->sub, "%u.%u.%u.%u", si.ip >> 24, (si.ip >> 16) & 255, (si.ip >> 8) & 255, si.ip & 255);
        snprintf(l->val, sizeof l->val, "%u/s", net_rate);
    }
    char sig[512];
    int n = snprintf(sig, sizeof sig, "%d|", nlv);
    for (int i = 0; i < nlv && n < (int)sizeof sig - 1; i++) n += snprintf(sig + n, sizeof sig - n, "%s|%s|%s|", lv[i].title, lv[i].sub, lv[i].val);
    if (!strcmp(sig, lv_sig)) return 0;
    memcpy(lv_sig, sig, sizeof sig);
    return 1;
}

static const char* live_icon(int k) { return k==LV_MUSIC?"music": k == LV_TIMER ? "timer" : k == LV_ASK ? "lock" : k == LV_PROG ? "terminal" : k == LV_DONE ? "check" : k == LV_NOTE ? "bell" : k == LV_COPY ? "copy" : "network"; }
static col_t live_col(int k) { return k==LV_MUSIC?HEX(0xff4166): k == LV_TIMER ? HEX(0xff9f0a) : k == LV_ASK ? HEX(0xffd60a) : k == LV_PROG || k == LV_DONE ? HEX(0x34d27b) : k == LV_NOTE ? HEX(0xbf8cff) : k == LV_COPY ? HEX(0x40c8e0) : HEX(0x2997ff); }
// the music's level as bars: the last few tenths of a second, newest on the right
static void lvl_bars(float x, float cy, float h, col_t c) {
    for (int i = 0; i < 4; i++) {
        float v = lvl_hist[2 + i];
        float bh = 3 + (h - 3) * clamp01(v * 1.6f);
        fill_rrect(x + i * 5, cy - bh / 2, 3, bh, 1.5f, c);
    }
}
static int isl_notice(int app, const char* title, const char* body) {
    if (P.island == 2) return 0;
    note_ev.app = app;
    snprintf(note_ev.title, sizeof note_ev.title, "%s", title);
    snprintf(note_ev.body, sizeof note_ev.body, "%s", body);
    note_ev.at = now_ms();
    live_poll();
    damage(isl_damage_rect());
    return 1;
}

static int isl_shown(void) { return P.island == 0 || (P.island == 1 && (nlv > 0 || shelf_count() > 0 || fdrag.on)); }
static float isl_val_w(const live_t* l) { return l->kind == LV_MUSIC && !*l->val ? 18 : text_tnum_w(F_SEMI, 12.5f, l->val, 0); }
static float isl_closed_w(void) {
    if (!nlv && shelf_count()) return 170;
    if (!nlv) return 104;   // nothing going on: a short pill (stage 80)
    float w = 14 + 18 + 8 + text_w(F_SEMI, 12.5f, lv[0].title) + 16 + isl_val_w(&lv[0]) + 14;
    if (nlv > 2) w += 22;
    return w < 160 ? 160 : w > 380 ? 380 : w;
}
// the second activity: a ball of its own beside the island
static rect_t isl_ball(float k) {
    float w = isl_closed_w();
    return R((int)(SW / 2 + w / 2 + 6), 3, 24, 24);
}
static int isl_row_h(const live_t* l) { return l->kind == LV_MUSIC ? 92 : 54; }
static int isl_has_shelf(void) { return shelf_count() > 0 || fdrag.on; }
#define SHELF_PX 104
static float isl_open_h(void) {
    float h = 12;
    if (!nlv && !isl_has_shelf()) h += 54;
    if (isl_has_shelf()) h += SHELF_PX;
    for (int i = 0; i < nlv; i++) h += isl_row_h(&lv[i]);
    return h + 44 + 8;
}
static rect_t isl_rect(float k) {
    float e = ease_out(k);
    float w = isl_closed_w() + (400 - isl_closed_w()) * e, h = 24 + (isl_open_h() - 24) * e;
    return R((int)(SW / 2 - w / 2), 3, (int)w, (int)h);
}
static rect_t isl_damage(void) { return R(SW / 2 - 260, 0, 520, (int)isl_open_h() + 70); }
static rect_t isl_damage_rect(void) { return isl_damage(); }

static void draw_island(void) {
    if (!isl_shown()) { nisl_hit = 0; return; }
    rect_t r = isl_rect(isl_k);
    if (rect_empty(rect_and(R(r.x - 20, 0, r.w + 40, r.h + 30), clip))) return;
    nisl_hit = 0;
    float e = ease_out(isl_k), rad = 12 + 10 * e;
    // liquid glass (stage 78): floats a little over what is behind
    shadow((float)r.x, (float)r.y, (float)r.w, (float)r.h, rad, 2 + 8 * e, 12 + 18 * e, 0, RGBA(0, 0, 0, (int)(34 + 56 * e)));
    int lt = liquid_glass((float)r.x, (float)r.y, (float)r.w, (float)r.h, rad, 1.f, &isl_mode);
    col_t wt = glass_ink(lt, 0), mt = glass_ink(lt, 1);
#define ACC(k) glass_accent(lt, live_col(k))
    // the timer rang: a soft ring of light for a few seconds
    if (tm_done) {
        int pulse = t_now - tm_done < 60000 && !P.motion;
        float ph = pulse ? 0.5f + 0.5f * sinf((float)(t_now - tm_done) / 160.f) : 0.6f;
        stroke_rrect((float)r.x + 1, (float)r.y + 1, (float)r.w - 2, (float)r.h - 2, rad - 1, 2, with_alpha(glass_accent(lt, HEX(0xff9f0a)), 0.35f + 0.5f * ph));
        if (pulse) busy = 1;
    }
    float ca = clamp01(1 - e * 2.5f), oa = clamp01(e * 2 - 1);
    if (ca > 0.01f && nlv) {
        live_t* l = &lv[0];
        float x = r.x + 14;
        if (l->kind == LV_MUSIC) {
            plutovg_canvas_save(cv);
            plutovg_canvas_set_opacity(cv, ca);
            player_art((int)x, r.y + 3, 18, 5);
            plutovg_canvas_restore(cv);
        } else {
            icon(live_icon(l->kind), x + 1, r.y + 4, 16, 2, with_alpha(ACC(l->kind), ca));
        }
        float vw = isl_val_w(l);
        float vx = r.x + r.w - 14 - vw - (nlv > 2 ? 22 : 0);
        clip_push(R((int)x + 26, r.y, (int)(vx - x - 26 - 8), 24));
        text(F_SEMI, 12.5f, x + 18 + 8, r.y + 5, with_alpha(wt, ca), l->title);
        clip_pop();
        if (l->kind == LV_MUSIC && !*l->val) lvl_bars(vx, r.y + 12, 14, with_alpha(ACC(l->kind), ca));
        else text_tnum(F_SEMI, 12.5f, vx, r.y + 5, with_alpha(ACC(l->kind), ca), l->val, 0);
        if (nlv > 2) {
            char m[8];
            snprintf(m, sizeof m, "+%d", nlv - 2);
            text(F_SEMI, 11, r.x + r.w - 14 - 16, r.y + 6, with_alpha(mt, ca), m);
        }
    }
    if (ca > 0.01f && !nlv && shelf_count()) {
        char m[32];
        snprintf(m, sizeof m, "%d kept", shelf_count());
        icon("tray", r.x + 15.f, r.y + 4.f, 16, 2, with_alpha(wt, ca));
        text(F_SEMI, 12.5f, r.x + 15 + 18 + 8.f, r.y + 5.f, with_alpha(wt, ca), shelf_count() == 1 ? "1 file kept" : m);
    }
    // nothing going on: a faint sign of what the island holds, brighter under the pointer
    if (ca > 0.01f && !nlv && !shelf_count()) {
        float ha = in_rect(r, mouse_x, mouse_y) ? 0.75f : 0.32f;
        icon("tray", SW / 2.f - 7, r.y + 5.f, 14, 2, with_alpha(wt, ca * ha));
    }
    // the second activity, as a ball of its own (it merges into the island as that opens)
    if (ca > 0.01f && nlv > 1) {
        rect_t b = isl_ball(isl_k);
        live_t* l = &lv[1];
        shadow((float)b.x, (float)b.y, 24, 24, 12, 2, 10, 0, RGBA(0, 0, 0, (int)(34 * ca)));
        int blt = liquid_glass((float)b.x, (float)b.y, 24, 24, 12, ca, &ball_mode);
        col_t bwt = glass_ink(blt, 0);
        if (l->kind == LV_MUSIC) {
            plutovg_canvas_save(cv);
            plutovg_canvas_set_opacity(cv, ca);
            player_art(b.x + 3, b.y + 3, 18, 9);
            plutovg_canvas_restore(cv);
        } else if (l->kind == LV_TIMER || l->kind == LV_PROG) {
            stroke_circle(b.x + 12.f, b.y + 12.f, 9, 2, with_alpha(bwt, 0.22f * ca));
            if (l->prog > 0.001f) stroke_arc(b.x + 12.f, b.y + 12.f, 9, -1.5708f, -1.5708f + 6.2832f * clamp01(l->prog), 2, with_alpha(glass_accent(blt, live_col(l->kind)), ca));
            icon(live_icon(l->kind), b.x + 7, b.y + 7, 10, 2, with_alpha(glass_accent(blt, live_col(l->kind)), ca));
        } else {
            icon(live_icon(l->kind), b.x + 5, b.y + 5, 14, 2, with_alpha(glass_accent(blt, live_col(l->kind)), ca));
        }
        if (nisl_hit < NHIT) { isl_hit[nisl_hit] = b; isl_hit_act[nisl_hit++] = 400; }
    }
    if (oa > 0.01f) {
        clip_push(r);
        float y = r.y + 12;
        if (!nlv && !isl_has_shelf()) {
            text_c(F_MED, 13, SW / 2.f, y + 18, with_alpha(mt, oa), "Nothing is going on right now");
            y += 54;
        }
        for (int i = 0; i < nlv; i++) {
            live_t* l = &lv[i];
            float x = r.x + 14, rw = r.w - 28;
            if (l->kind == LV_MUSIC) {
                // the player: cover, song and artist, the level, where it is, and its buttons
                plutovg_canvas_save(cv);
                plutovg_canvas_set_opacity(cv, oa);
                player_art((int)x, (int)y + 2, 48, 10);
                plutovg_canvas_restore(cv);
                clip_push(R((int)x + 60, (int)y, (int)(rw - 60 - 30), 50));
                text(F_SEMI, 13.5f, x + 60, y + 6, with_alpha(wt, oa), l->title);
                text(F_REG, 11.5f, x + 60, y + 25, with_alpha(mt, oa), l->sub);
                clip_pop();
                if (player_playing()) lvl_bars(x + rw - 18, y + 16, 18, with_alpha(ACC(l->kind), oa));
                else text_r(F_MED, 11.5f, x + rw, y + 10, with_alpha(mt, oa), "Paused");
                unsigned at = player_seconds(), len = player_length();
                char a[16], b2[16];
                snprintf(a, sizeof a, "%u:%02u", at / 60, at % 60);
                snprintf(b2, sizeof b2, "-%u:%02u", (len > at ? len - at : 0) / 60, (len > at ? len - at : 0) % 60);
                float py = y + 60;
                text_tnum(F_MED, 10.5f, x, py - 6, with_alpha(mt, oa), a, 0);
                float bw2 = text_tnum_w(F_MED, 10.5f, b2, 0);
                text_tnum(F_MED, 10.5f, x + rw - bw2, py - 6, with_alpha(mt, oa), b2, 0);
                float bx0 = x + 36, bw0 = rw - 72 - bw2 + 24;
                fill_rrect(bx0, py, bw0, 4, 2, with_alpha(wt, 0.16f * oa));
                fill_rrect(bx0, py, bw0 * clamp01(l->prog), 4, 2, with_alpha(wt, 0.9f * oa));
                // back, play or pause, next
                const char* ic3[3] = { "prev", player_playing() ? "pause" : "play", "next" };
                for (int k2 = 0; k2 < 3; k2++) {
                    float cx = SW / 2.f + (k2 - 1) * 46.f, cy = py + 16;
                    icon(ic3[k2], cx - 9, cy - 4, 18, 2, with_alpha(wt, oa));
                    if (nisl_hit < NHIT) { isl_hit[nisl_hit] = R((int)cx - 18, (int)cy - 10, 36, 30); isl_hit_act[nisl_hit++] = 300 + k2; }
                }
                if (nisl_hit < NHIT) { isl_hit[nisl_hit] = R((int)x, (int)y, (int)rw, 52); isl_hit_act[nisl_hit++] = i; }
                y += isl_row_h(l);
                continue;
            }
            fill_circle(x + 17, y + 21, 17, with_alpha(ACC(l->kind), 0.20f * oa));
            icon(live_icon(l->kind), x + 17 - 9, y + 12, 18, 2, with_alpha(ACC(l->kind), oa));
            float vw = text_tnum_w(F_SEMI, 15, l->val, 0);
            text_tnum(F_SEMI, 15, x + rw - vw, y + 10, with_alpha(wt, oa), l->val, 0);
            clip_push(R((int)x + 44, (int)y, (int)(rw - 44 - vw - 12), 50));
            text(F_SEMI, 13.5f, x + 44, y + 5, with_alpha(wt, oa), l->title);
            text(F_REG, 11.5f, x + 44, y + 24, with_alpha(mt, oa), l->sub);
            clip_pop();
            if (l->kind == LV_TIMER || l->kind == LV_PROG || l->kind == LV_COPY) {
                fill_rrect(x + 44, y + 42, rw - 44, 3, 1.5f, with_alpha(wt, 0.14f * oa));
                fill_rrect(x + 44, y + 42, (rw - 44) * clamp01(l->prog), 3, 1.5f, with_alpha(ACC(l->kind), oa));
            }
            if (nisl_hit < NHIT) { isl_hit[nisl_hit] = R((int)x, (int)y, (int)rw, 50); isl_hit_act[nisl_hit++] = i; }
            y += 54;
        }
        // the shelf (stage 78): files kept here to hand on; a dragged file can be dropped on it
        if (isl_has_shelf()) {
            if (nlv) { line_h(r.x + 14, (int)y, r.w - 28, with_alpha(wt, 0.10f * oa)); }
            float x = r.x + 14, rw = r.w - 28, sy = y + 8;
            icon("tray", x, sy + 1, 16, 2, with_alpha(mt, oa));
            text(F_SEMI, 12.5f, x + 22, sy + 1, with_alpha(wt, oa), "Shelf");
            int n = shelf_count();
            if (n) {
                char c[24];
                snprintf(c, sizeof c, "%d", n);
                text(F_MED, 12, x + 22 + text_w(F_SEMI, 12.5f, "Shelf") + 8, sy + 2, with_alpha(mt, oa), c);
                if (!fdrag.on) {
                    float cw = text_w(F_MED, 12, "Clear") + 20;
                    fill_rrect(x + rw - cw, sy - 3, cw, 22, 11, with_alpha(wt, 0.10f * oa));
                    text_c(F_MED, 12, x + rw - cw / 2, sy + 1, with_alpha(wt, oa), "Clear");
                    if (nisl_hit < NHIT) { isl_hit[nisl_hit] = R((int)(x + rw - cw), (int)sy - 3, (int)cw, 22); isl_hit_act[nisl_hit++] = 700; }
                }
            }
            float ty = sy + 26;
            int drop = fdrag.on && fdrag.src == 0;
            if (drop) {
                int over = in_rect(r, mouse_x, mouse_y);
                col_t ac = glass_accent(lt, T.accent);
                if (over) fill_rrect(x, ty, rw, 66, 14, with_alpha(ac, 0.22f * oa));
                for (float dx = 0; dx < rw - 14; dx += 12) {   // a dashed edge
                    fill_rrect(x + 7 + dx, ty, 6, 1.5f, 0.7f, with_alpha(ac, oa));
                    fill_rrect(x + 7 + dx, ty + 64.5f, 6, 1.5f, 0.7f, with_alpha(ac, oa));
                }
                for (float dy = 0; dy < 52; dy += 12) {
                    fill_rrect(x, ty + 7 + dy, 1.5f, 6, 0.7f, with_alpha(ac, oa));
                    fill_rrect(x + rw - 1.5f, ty + 7 + dy, 1.5f, 6, 0.7f, with_alpha(ac, oa));
                }
                text_c(F_SEMI, 13, SW / 2.f, ty + 16, with_alpha(wt, oa), over ? "Let go to keep it" : "Drop here to keep it");
                char cut[96];
                text_fit(F_REG, 11.5f, fdrag.name, rw - 40, cut, sizeof cut);
                text_c(F_REG, 11.5f, SW / 2.f, ty + 36, with_alpha(mt, oa), cut);
            } else if (!n) {
                text_c(F_REG, 12, SW / 2.f, ty + 22, with_alpha(mt, oa), "Drag a file here from File Explorer to keep it");
            } else {
                int fit = (int)((rw + 8) / 72);
                if (shelf_off >= n) shelf_off = 0;
                int left = n - shelf_off;
                int paged = n > fit;
                int show = paged ? (left > fit - 1 ? fit - 1 : left) : n;
                for (int i = 0; i < show; i++) {
                    const shelf_item_t* it = shelf_item(shelf_off + i);
                    float tx = x + i * 72;
                    rect_t tr = R((int)tx, (int)ty, 64, 66);
                    int hov = in_rect(tr, mouse_x, mouse_y);
                    fill_rrect(tx, ty, 64, 46, 12, with_alpha(wt, (hov ? 0.16f : 0.09f) * oa));
                    const char* k = file_kind(it->name, it->dir);
                    col_t ic = it->gone ? with_alpha(mt, 0.5f * oa) : with_alpha(it->dir ? glass_accent(lt, T.accent) : wt, oa);
                    icon(!strcmp(k, "folder") ? "folder-sm" : k, tx + 32 - 12, ty + 11, 24, 1.8f, ic);
                    char cut[96];
                    text_fit(F_REG, 10.5f, it->name, 68, cut, sizeof cut);
                    text_c(F_REG, 10.5f, tx + 32, ty + 50, with_alpha(it->gone ? mt : wt, oa), cut);
                    if (hov && !fdrag.on) {
                        fill_circle(tx + 58, ty + 6, 8, with_alpha(lt ? HEX(0x3c3c44) : HEX(0xe8e8ee), oa));
                        icon("x", tx + 58 - 5, ty + 1, 10, 2.2f, with_alpha(lt ? HEX(0xffffff) : HEX(0x141418), oa));
                        if (nisl_hit < NHIT) { isl_hit[nisl_hit] = R((int)tx + 48, (int)ty - 4, 20, 20); isl_hit_act[nisl_hit++] = 600 + shelf_off + i; }
                    }
                    if (nisl_hit < NHIT) { isl_hit[nisl_hit] = tr; isl_hit_act[nisl_hit++] = 500 + shelf_off + i; }
                }
                if (paged) {
                    float tx = x + show * 72;
                    int rest = n - shelf_off - show;
                    fill_rrect(tx, ty, 64, 46, 12, with_alpha(wt, 0.06f * oa));
                    char m[16];
                    if (rest > 0) snprintf(m, sizeof m, "+%d", rest); else snprintf(m, sizeof m, "%d", n);
                    text_c(F_SEMI, 14, tx + 32, ty + 14, with_alpha(mt, oa), m);
                    text_c(F_REG, 10.5f, tx + 32, ty + 50, with_alpha(mt, oa), rest > 0 ? "more" : "first");
                    if (nisl_hit < NHIT) { isl_hit[nisl_hit] = R((int)tx, (int)ty, 64, 66); isl_hit_act[nisl_hit++] = 800; }
                }
            }
            y += SHELF_PX;
        }
        // the timer's buttons
        line_h(r.x + 14, (int)y, r.w - 28, with_alpha(wt, 0.10f * oa));
        y += 10;
        if (tm_end) {
            const char* lb = tm_done ? "Put the timer away" : "Stop the timer";
            float bw = text_w(F_MED, 12.5f, lb) + 28;
            fill_rrect(SW / 2.f - bw / 2, y, bw, 26, 13, with_alpha(wt, 0.12f * oa));
            text_c(F_MED, 12.5f, SW / 2.f, y + 6, with_alpha(wt, oa), lb);
            if (nisl_hit < NHIT) { isl_hit[nisl_hit] = R((int)(SW / 2.f - bw / 2), (int)y, (int)bw, 26); isl_hit_act[nisl_hit++] = 100; }
        } else {
            float bx = r.x + 14;
            icon("timer", bx, y + 5, 16, 2, with_alpha(mt, oa));
            text(F_MED, 12.5f, bx + 22, y + 6, with_alpha(mt, oa), "Timer");
            float bw = 62, gx = r.x + r.w - 14 - 4 * bw - 3 * 6;
            for (int i = 0; i < 4; i++) {
                char m[16];
                snprintf(m, sizeof m, "%d min", TM_MIN[i]);
                float tx = gx + i * (bw + 6);
                fill_rrect(tx, y, bw, 26, 13, with_alpha(wt, 0.12f * oa));
                text_c(F_MED, 12.5f, tx + bw / 2, y + 6, with_alpha(wt, oa), m);
                if (nisl_hit < NHIT) { isl_hit[nisl_hit] = R((int)tx, (int)y, (int)bw, 26); isl_hit_act[nisl_hit++] = 200 + i; }
            }
        }
        clip_pop();
    }
#undef ACC
}

static void isl_step(void) {
    float k = approach(isl_k, isl_kt, 70);
    if (k != isl_k) { isl_k = k; damage(isl_damage()); }
    if (player_playing() && (isl_shown() || locked) && !P.motion) {
        if (t_now - lvl_t >= 100) {
            lvl_t = t_now;
            memmove(lvl_hist, lvl_hist + 1, sizeof lvl_hist - sizeof lvl_hist[0]);
            lvl_hist[5] = player_level();
            if (locked) { damage(R(SW / 2 - 260, 0, 520, 32)); damage(lkp_rect()); }
            else damage(R(SW / 2 - 260, 0, 520, isl_k > 0.05f ? (int)isl_open_h() + 10 : 32));
        }
        busy = 1;
    }
}
// 1: the click was the island's
static int isl_click(int x, int y) {
    if (!isl_shown() || locked) return 0;
    rect_t r = isl_rect(isl_k);
    if (isl_k < 0.1f && nlv > 1 && in_rect(isl_ball(isl_k), x, y)) {
        if (lv[1].app >= 0) open_app(lv[1].app);
        return 1;
    }
    if (!in_rect(r, x, y)) {
        if (isl_kt > 0) { isl_kt = 0; damage(isl_damage()); }
        return 0;
    }
    if (isl_k < 0.9f) { isl_kt = 1; damage(isl_damage()); return 1; }
    for (int i = 0; i < nisl_hit; i++) {
        if (!in_rect(isl_hit[i], x, y)) continue;
        int a = isl_hit_act[i];
        if (a == 100) timer_program(0, 0);
        else if (a == 300 || a == 302) { player_step(a == 300 ? -1 : 1); live_poll(); damage(isl_damage()); }
        else if (a == 301) { player_toggle(); live_poll(); damage(isl_damage()); }
        else if (a == 400) continue;
        else if (a == 700) { shelf_clear(); shelf_off = 0; damage(isl_damage()); }
        else if (a >= 600 && a < 600 + SHELF_MAX) { shelf_remove(a - 600); damage(isl_damage()); }
        else if (a >= 500 && a < 500 + SHELF_MAX) {
            const shelf_item_t* it = shelf_item(a - 500);
            if (it) { file_drag_arm(1, a - 500, it->path, it->dir, x, y); shelf_pend = a - 500; }
        }
        else if (a == 800) { shelf_off += 4; if (shelf_off >= shelf_count()) shelf_off = 0; damage(isl_damage()); }
        else if (a >= 200 && a < 204) clock_start_timer(TM_MIN[a - 200] * 60u);
        else if (a >= 0 && a < nlv) {
            if (lv[a].kind == LV_TIMER && tm_done) timer_program(0, 0);
            else if (lv[a].app >= 0) { isl_kt = 0; open_app(lv[a].app); }
        }
        return 1;
    }
    return 1;
}
uint64_t timer_left(void) {
    uint64_t t=now_ms();
    return tm_end>t ? tm_end-t : 0;
}
uint64_t timer_length(void) { return tm_end?tm_len:0; }
void timer_program(uint64_t length,uint64_t remaining) {
    damage(isl_damage());
    tm_len=length; tm_end=remaining?now_ms()+remaining:0; tm_done=0;
    live_poll(); damage(isl_damage());
    for (int i = 0; i < nwin; i++) if (wins[i].app == A_CLOCK && !wins[i].min)
        damage(win_body(&wins[i]));
}
static void isl_hover(void) {
    if (!isl_shown() || locked) return;
    int in = in_rect(isl_rect(isl_k), mouse_x, mouse_y);
    // a file from File Explorer: the island opens as it comes near the top
    if (fdrag.on && fdrag.src == 0) in = in || in_rect(R(SW / 2 - 260, 0, 520, 110), mouse_x, mouse_y);
    float kt = in ? 1 : 0;
    if (kt != isl_kt) { isl_kt = kt; damage(isl_damage()); }
}

// the lock screen's row: small chips under the clock
static void live_row_draw(float cy, float a) {
    if (a <= 0.01f) return;
    char c[5][48];
    const char* ic[5];
    int n = 0;
    for (int i = 0; i < nlv && n < 3; i++) {
        if (lv[i].kind == LV_TIMER) { snprintf(c[n], 48, "%s %s", lv[i].title, lv[i].val); ic[n++] = "timer"; }
        else if (lv[i].kind == LV_ASK) { snprintf(c[n], 48, "A program is asking"); ic[n++] = "lock"; }
    }
    if (si.net_up) snprintf(c[n], 48, "%u.%u.%u.%u", si.ip >> 24, (si.ip >> 16) & 255, (si.ip >> 8) & 255, si.ip & 255);
    else snprintf(c[n], 48, "Offline");
    ic[n++] = "wifi";
    char mb[24];
    fmt_bytes(si.mem_free, mb, sizeof mb);
    snprintf(c[n], 48, "%s free", mb); ic[n++] = "cpu";
    if (lv_progs) { snprintf(c[n], 48, lv_progs == 1 ? "1 program" : "%d programs", lv_progs); ic[n++] = "terminal"; }
    float wsum = 0, ws[5];
    for (int i = 0; i < n; i++) { ws[i] = 12 + 14 + 6 + text_w(F_MED, 12.5f, c[i]) + 12; wsum += ws[i]; }
    wsum += (n - 1) * 8;
    float x = SW / 2.f - wsum / 2;
    col_t w = HEX(0xFFFFFF);
    for (int i = 0; i < n; i++) {
        plutovg_canvas_save(cv);
        plutovg_canvas_set_opacity(cv, a);
        glass_rrect(x, cy, ws[i], 28, 14, RGBA(0, 0, 0, 60));
        hairline_rrect(x, cy, ws[i], 28, 14, RGBA(255, 255, 255, 60));
        plutovg_canvas_restore(cv);
        icon(ic[i], x + 12, cy + 7, 14, 2, with_alpha(w, 0.9f * a));
        text(F_MED, 12.5f, x + 12 + 14 + 6, cy + 6, with_alpha(w, 0.95f * a), c[i]);
        x += ws[i] + 8;
    }
}
static float live_row_y(void) { return lk_top() + lclk.digits_h + 26; }

// --- The lock screen's island and player (stage 76) --------------------------------------
// The island stays at the top, closed, as it is on the desktop. While music plays, a glass
// card low on the screen shows the song, where it is, and back, play or pause and next,
// which work without unlocking (as on a phone); it gives way to the password.
static int lock_has_island(void) { return P.island != 2 && nlv > 0; }
static void lock_island(void) {
    float k = isl_k, kt = isl_kt;
    isl_k = isl_kt = 0;
    draw_island();
    isl_k = k; isl_kt = kt;
    nisl_hit = 0;
}
static rect_t lkp_rect(void) { return R(SW / 2 - 190, SH - 66 - 28 - 96, 380, 96); }
static rect_t lkp_hit[3];
static int lkp_shown, lkp_mode;
static void lock_player_draw(float a) {
    lkp_shown = 0;
    if (a <= 0.01f || !player_active()) return;
    rect_t c = lkp_rect();
    col_t w = HEX(0xFFFFFF), m = RGBA(255, 255, 255, 170);
    plutovg_canvas_save(cv);
    plutovg_canvas_set_opacity(cv, a);
    plutovg_canvas_restore(cv);
    shadow((float)c.x, (float)c.y, (float)c.w, (float)c.h, 22, 8, 28, 0, RGBA(0, 0, 0, (int)(60 * a)));
    int lt = liquid_glass((float)c.x, (float)c.y, (float)c.w, (float)c.h, 22, a, &lkp_mode);
    w = glass_ink(lt, 0); m = glass_ink(lt, 1);
    plutovg_canvas_save(cv);
    plutovg_canvas_set_opacity(cv, a);
    player_art(c.x + 14, c.y + 14, 50, 10);
    plutovg_canvas_restore(cv);
    live_t* l = NULL;
    for (int i = 0; i < nlv; i++) if (lv[i].kind == LV_MUSIC) l = &lv[i];
    if (!l) return;
    float tx = c.x + 76, tw = c.w - 76 - 16 - 30;
    clip_push(R((int)tx, c.y + 10, (int)tw, 44));
    text(F_SEMI, 14, tx, c.y + 16, with_alpha(w, a), l->title);
    text(F_REG, 12, tx, c.y + 35, with_alpha(m, a), l->sub);
    clip_pop();
    if (player_playing()) lvl_bars(c.x + c.w - 16 - 18, c.y + 28, 18, with_alpha(glass_accent(lt, HEX(0xff4166)), a));
    unsigned at = player_seconds(), len = player_length();
    char s1[16], s2[16];
    snprintf(s1, sizeof s1, "%u:%02u", at / 60, at % 60);
    snprintf(s2, sizeof s2, "-%u:%02u", (len > at ? len - at : 0) / 60, (len > at ? len - at : 0) % 60);
    float py = c.y + 72, bx = tx + 34, bw = c.w - 76 - 16 - 68;
    text_tnum(F_MED, 10.5f, tx, py - 6, with_alpha(m, a), s1, 0);
    text_tnum(F_MED, 10.5f, c.x + c.w - 16 - text_tnum_w(F_MED, 10.5f, s2, 0), py - 6, with_alpha(m, a), s2, 0);
    fill_rrect(bx, py, bw, 4, 2, with_alpha(w, 0.2f * a));
    fill_rrect(bx, py, bw * clamp01(l->prog), 4, 2, with_alpha(w, 0.9f * a));
    // the buttons sit on the card's right, above the bar
    const char* ic3[3] = { "prev", player_playing() ? "pause" : "play", "next" };
    for (int k = 0; k < 3; k++) {
        float cx = c.x + c.w / 2.f + 30 + (k - 1) * 40.f, cy = c.y + 50;
        icon(ic3[k], cx - 8, cy - 8, 16, 2, with_alpha(w, a));
        lkp_hit[k] = R((int)cx - 17, (int)cy - 14, 34, 28);
    }
    lkp_shown = 1;
}
static int lock_player_click(int x, int y) {
    if (!lkp_shown || !in_rect(lkp_rect(), x, y)) return 0;
    for (int k = 0; k < 3; k++) if (in_rect(lkp_hit[k], x, y)) {
        if (k == 1) player_toggle(); else player_step(k == 0 ? -1 : 1);
        live_poll();
        damage(lkp_rect());
        damage(R(SW / 2 - 260, 0, 520, 40));
        return 1;
    }
    return 1;   // the card itself: nothing to do, and the password stays down
}

static void render(rect_t d) {
    uint64_t t0 = now_ms();
    clip = d;
    plutovg_canvas_save(cv);
    plutovg_canvas_clip_rect(cv, (float)d.x, (float)d.y, (float)d.w, (float)d.h);
    if (locked) {
        draw_lock();
    } else if (overlay == OV_LAUNCH && ov_k >= 1.f) {
        // The finished launcher paints an opaque wallpaper over every window.
        draw_launcher_in();
    } else {
        blit_surface(wall, 0, 0);
        win_t* order[MAXWIN];
        int n = 0;
        for (int i = 0; i < nwin; i++) if (!wins[i].min && !wins[i].hide) order[n++] = &wins[i];
        for (int i = 1; i < n; i++) for (int j = i; j > 0 && order[j]->z < order[j - 1]->z; j--) { win_t* t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
        win_t* f = front();
        for (int i = 0; i < n; i++) draw_window(order[i], order[i] == f);
        if (overlay == OV_LAUNCH) {
            wan_draw();
            faded(draw_launcher_in, R(0, 0, SW, SH), ov_k);
        } else {
            draw_menubar();
            draw_island();
            draw_dock();
            wan_draw();
            if (toast >= 0) faded(draw_toast, R(SW - 340 - 60, 0, 400, 200), toast_k);
            if (overlay == OV_SPOT) faded(draw_spotlight, ov_area(OV_SPOT), ov_k);
            if (overlay == OV_CONTROL) faded(draw_control, ov_area(OV_CONTROL), ov_k);
            if (overlay == OV_NOTIF) faded(draw_notif, ov_area(OV_NOTIF), ov_k);
            if (menu_open >= 0) { rect_t r = menu_rect(menu_open); faded(draw_menu, R(r.x - 70, r.y - 40, r.w + 140, r.h + 130), menu_k); }
        }
    }
    if (!locked) drag_chip_draw();
    draw_curtain();
    if (P.bright < 100) dim_rect(d, (100 - P.bright) / 180.f);
    plutovg_canvas_restore(cv);
    clip = R(0, 0, SW, SH);
    frame_us = (uint32_t)((now_ms() - t0) * 1000);
    if (locked && d.w == SW && d.h == SH && frame_us > 40000 && !lk_made_now) lock_slow = 1;
    lk_made_now = 0;
}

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
    if (overlay == OV_LAUNCH) {
        for (int i = 0; i < 12; i++) {
            rect_t tile = launch_tile(i);
            if (in_rect(tile, nx, ny) != in_rect(tile, mouse_x, mouse_y))
                damage(tile);
        }
        for(int i=0;i<3;i++) {
            rect_t card=launch_widget(i),btn=quick_button(card);
            if(in_rect(card,nx,ny)!=in_rect(card,mouse_x,mouse_y) ||
               in_rect(btn,nx,ny)!=in_rect(btn,mouse_x,mouse_y)) damage(card);
        }
    }
    if(overlay==OV_SPOT) {
        int items[A_COUNT],n=spot_results(items);
        rect_t p=spot_panel(n);
        for(int i=0;i<n;i++) if(in_rect(spot_item(p,i),nx,ny) && i!=search_row) {
            damage(spot_item(p,search_row)); search_row=i; damage(spot_item(p,i)); break;
        }
    }
    rect_t old = R(mouse_x, mouse_y, 12, 19);
    mouse_x = nx; mouse_y = ny;
    show(old);
    show(R(mouse_x, mouse_y, 12, 19));
}

// --- Input -------------------------------------------------------------------------------------
static int win_at(int x, int y) {
    int best = -1;
    for (int i = 0; i < nwin; i++) {
        if (wins[i].min || wins[i].hide || !in_rect(win_rect(&wins[i]), x, y)) continue;
        if (best < 0 || wins[i].z > wins[best].z) best = i;
    }
    return best;
}

static void isl_hover(void);
static void file_drag_end(int x, int y);
static void hover_update(void) {
    isl_hover();
    int hd = -1;
    if (!locked && overlay==OV_NONE && menu_open<0) {
        int it[A_COUNT], n = dock_items(it);
        hd=dock_hit(mouse_x,mouse_y,n);
    }
    if (hd != hover_dock) { hover_dock = hd; damage(dock_damage()); }
    int hm = -1;
    int status=-1;
    if (!locked && overlay != OV_LAUNCH && mouse_y < 30) {
        for (int i = 0; i < mb_n; i++) if (in_rect(mb_hit[i], mouse_x, mouse_y)) hm = i;
        if (in_rect(mbr_logo, mouse_x, mouse_y)) hm = 99;
        rect_t extras[]={mbr_clock,mbr_wifi,mbr_search,mbr_ctl,mbr_cpu};
        for(int i=0;i<5;i++) if(in_rect(extras[i],mouse_x,mouse_y)) status=i;
    }
    if(status!=status_hover) { status_hover=status; damage(R(0,0,SW,30)); }
    if (hm != hover_menu) {
        hover_menu = hm;
        if (menu_open >= 0 && hm >= 0 && hm != 99 && mb_kind[hm] != menu_open) { menu_open = mb_kind[hm]; menu_x = mb_hit[hm].x; menu_hover = -1; damage_all(); }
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
}

static void network_settings(void) {
    overlay = OV_NONE;
    open_app(A_SETTINGS);
    for (int i = 0; i < nwin; i++) if (wins[i].app == A_SETTINGS) {
        wins[i].sel = 3;
        wins[i].sub = 0;
    }
    damage_all();
}

static void click(int x, int y) {
    if (locked) {
        lk_active = now_ms();
        if (lk_e < 0.3f && lock_player_click(x, y)) return;
        if (lk_target < 1 || lk_e < 0.9f) { if (!si.users && !lock_wait) unlock(); else lock_wake(); return; }
        if (lock_wait) return;
        float by = lk_group_y();
        // the name: the next account, when there are several
        if (si.users > 1 && in_rect(R(SW / 2 - 120, (int)by + 76 + 8, 240, 30), x, y)) { lock_who = (lock_who + 1) % (si.users < 4 ? (int)si.users : 4); damage_all(); return; }
        if (!si.users) { unlock(); return; }
        float fw = 18 + 180 + 8 + 34 + 4, fx = (SW - fw) / 2, fy = by + 76 + 16 + 21 + 16;
        if (in_rect(R((int)(fx + fw - 40), (int)fy, 40, 42), x, y)) lock_submit();
        return;
    }
    if (menu_open < 0 && overlay == OV_NONE && isl_click(x, y)) return;
    if (menu_open >= 0) {
        int h = menu_hit(x, y);
        if (h >= 0) {
            mi_t m[MAX_MENU_ITEMS];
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
        if(in_rect(clear_button(launch_search()),x,y)) {
            if(!queryn) overlay=OV_NONE;
            queryn=search_row=0; query[0]=0; damage_all(); return;
        }
        if (in_rect(launch_search(), x, y)) return;
        if (widget_hit(x,y)) return;
        int a = launcher_hit(x, y);
        launch_result(a);
        return;
    }
    if (overlay == OV_SPOT) {
        int res[A_COUNT], n = spot_results(res);
        rect_t panel=spot_panel(n);
        if(queryn && in_rect(clear_button(R(panel.x,panel.y,panel.w,62)),x,y)) {
            queryn=search_row=0; query[0]=0; damage_all(); return;
        }
        for(int i=0;i<n;i++) if(in_rect(spot_item(panel,i),x,y)) { launch_result(res[i]); return; }
        if(!in_rect(panel,x,y)) { overlay=OV_NONE; damage_all(); }
        return;
    }
    if (overlay == OV_CONTROL) {
        rect_t r = cc_rect();
        if (!in_rect(r, x, y)) { overlay = OV_NONE; damage_all(); return; }
        float tx = r.x + 12, ty = r.y + 12, tw = (r.w - 24 - 10) / 2.f;
        if (in_rect(R((int)(tx + tw + 10), (int)ty, (int)tw, 52), x, y)) { P.theme = !P.theme; theme_apply(); if (P.wall) wall_build(); prefs_save(); damage_all(); }
        else if (in_rect(R((int)(tx + tw + 10), (int)ty + 52, (int)tw, 52), x, y)) { P.focus = !P.focus; prefs_save(); damage_all(); }
        else if (in_rect(R((int)tx, (int)ty, (int)tw, 52), x, y)) network_settings();
        else if (in_rect(cc_music,x,y)) {
            if (*player_title() && x>=cc_music.x+cc_music.w-55) { player_toggle(); damage(r); }
            else { overlay=OV_NONE; open_app(A_MUSIC); }
        } else if (player_available() && in_rect(R(cc_volume_track.x-10,cc_volume_track.y-14,cc_volume_track.w+20,34),x,y)) {
            slider_drag=2;
            player_volume(100*(x-cc_volume_track.x)/cc_volume_track.w); damage_all();
        } else if (in_rect(R(cc_bright_track.x - 10, cc_bright_track.y - 14, cc_bright_track.w + 20, 34), x, y)) slider_drag = 1;
        return;
    }
    if (overlay == OV_NOTIF) {
        rect_t r = R(SW - 340, 30, 340, SH - 30);
        float bottom = notif_list_y() + 30 + nnotes * 78;
        if (!in_rect(r, x, y) || y > bottom) { overlay = OV_NONE; damage_all(); return; }
        float cy = notif_list_y();
        if (y > cy - 4 && y < cy + 20 && x > SW - 100) { nnotes = 0; toast = -1; damage_all(); }
        return;
    }
    // the menu bar
    if (y < 30) {
        for (int i = 0; i < mb_n; i++)
            if (in_rect(mb_hit[i], x, y)) { menu_open = mb_kind[i]; menu_x = mb_hit[i].x; menu_hover = -1; damage_all(); return; }
        if (in_rect(mbr_logo, x, y)) { overlay = OV_LAUNCH; queryn = search_row = 0; query[0] = 0; damage_all(); return; }
        if (in_rect(mbr_cpu, x, y)) { open_app(A_MONITOR); return; }
        if (in_rect(mbr_wifi, x, y)) { network_settings(); return; }
        if (in_rect(mbr_ctl, x, y)) { overlay = overlay == OV_CONTROL ? OV_NONE : OV_CONTROL; damage_all(); return; }
        if (in_rect(mbr_search, x, y)) { menu_act(50); return; }
        if (in_rect(mbr_clock, x, y)) { overlay = OV_NOTIF; damage_all(); return; }
        return;
    }
    // the toast
    if (toast >= 0 && in_rect(R(SW - 330, 40, 320, 62), x, y)) { int a = notes[toast].app; toast = -1; damage_all(); open_app(a); return; }
    // the dock
    int it[A_COUNT], n = dock_items(it);
    int hit=dock_hit(x,y,n);
    if(hit>=0) {
        dk_press=hit; dk_press_t=now_ms(); busy=1;
        if(hit==n) { overlay=OV_LAUNCH; queryn=search_row=0; query[0]=0; damage_all(); }
        else open_app(it[hit]);
        return;
    }
    if(in_rect(dock_rect(),x,y)) return;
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
    if (ch == 1) { win_minimize(w); return; }
    if (ch == 2) { win_zoom(w); return; }
    if (y < r.y + tb) {
        static uint64_t last_tb; static int last_id;
        if (last_id == id && now_ms() - last_tb < 400) { win_zoom(w); last_tb = 0; return; }
        last_tb = now_ms(); last_id = id;
        if (!w->max) { drag = 1; drag_win = id; drag_dx = x - w->x; drag_dy = y - w->y; }
        return;
    }
    if (!w->max && x >= r.x + r.w - 16 && y >= r.y + r.h - 16) { drag = 2; drag_win = id; drag_w0 = w->w; drag_h0 = w->h; drag_mx = x; drag_my = y; return; }
    if (app_click(w, win_body(w), x, y, 1)) damage(win_body(w));
}


static win_t* win_by_id(int id) { for (int i = 0; i < nwin; i++) if (wins[i].id == id) return &wins[i]; return NULL; }
win_t* shell_win_by_id(int id) { return win_by_id(id); }

// --- Programs' windows (stage 73): progwin.c asks for them here ----------------------
win_t* shell_prog_open(int prog, int w, int h, int x, int y) {
    if (nwin == MAXWIN) return NULL;
    win_t* n = &wins[nwin];
    memset(n, 0, sizeof *n);
    n->app = A_PROGRAM;
    n->prog = prog;
    n->id = next_id++;
    n->w = w; n->h = h;
    int k = nwin % 5;
    if (x < 0 || y < 0) { x = (SW - w) / 2 + k * 24; y = 60 + k * 24; }
    if (x > SW - 80) x = SW - 80;
    if (y > SH - 80) y = SH - 80;
    if (y < 34) y = 34;
    if (x < -w + 80) x = -w + 80;
    n->x = x; n->y = y;
    n->z = ++ztop;
    nwin++;
    overlay = OV_NONE;
    dk_bounce[A_PROGRAM] = P.motion ? 0 : now_ms();
    wan_start(n, WA_OPEN, R(0, 0, 0, 0));
    damage_all();
    return n;
}
void shell_prog_gone(win_t* w) {
    for (int i = 0; i < nwin; i++) if (&wins[i] == w) {
        prog_gone_now = 1;
        close_win(i);
        prog_gone_now = 0;
        return;
    }
}
void shell_prog_show(win_t* w, int shown) {
    if (shown && w->min) { w->min = 0; raise_win(w); wan_start(w, WA_RESTORE, R(0, 0, 0, 0)); }
    else if (!shown && !w->min) win_minimize(w);
    damage_all();
}

static void photo_motion(int x,int y,int release) {
    for (int i=0;i<nwin;i++) if (wins[i].app==A_PHOTOS) {
        rect_t b=win_body(&wins[i]);
        photos_drag(b,x,y,release);
        damage(b); break;
    }
}
static void file_drag_move(int x, int y);
static void pointer_move(int x, int y) {
    if (fdrag.armed) { file_drag_move(x, y); if (fdrag.on) return; }
    if (photos_dragging()) { photo_motion(x,y,0); return; }
    if (player_drag(x,0)) return;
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
            win_min_size(w);
            if (w->app>A_MUSIC) {
                if(w->w>SW-12) w->w=SW-12;
                if(w->h>SH-110) w->h=SH-110;
            }
        }
        damage(win_bounds(w));
        return;
    }
    if (slider_drag==2) {
        player_volume(100*(x-cc_volume_track.x)/cc_volume_track.w); damage_all(); return;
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

// --- Files dragged about (stage 78): onto the island's shelf, into a folder, to an app ---------
static rect_t chip_rect(int x, int y) {
    float w = text_w(F_MED, 12.5f, fdrag.name) + 44;
    if (w > 260) w = 260;
    return R(x + 10, y + 12, (int)w, 30);
}
static int chip_mode;
static void drag_chip_draw(void) {
    if (!fdrag.on) return;
    rect_t c = chip_rect(mouse_x, mouse_y);
    if (rect_empty(rect_and(R(c.x - 20, c.y - 20, c.w + 40, c.h + 40), clip))) return;
    shadow((float)c.x, (float)c.y, (float)c.w, (float)c.h, 15, 6, 18, 0, RGBA(0, 0, 0, 70));
    int lt = liquid_glass((float)c.x, (float)c.y, (float)c.w, (float)c.h, 15, 1.f, &chip_mode);
    const char* k = file_kind(fdrag.name, fdrag.dir);
    icon(!strcmp(k, "folder") ? "folder-sm" : k, c.x + 10.f, c.y + 7.f, 16, 2, glass_ink(lt, 0));
    char cut[96];
    text_fit(F_MED, 12.5f, fdrag.name, c.w - 38, cut, sizeof cut);
    text(F_MED, 12.5f, c.x + 34.f, c.y + 7.f, glass_ink(lt, 0), cut);
}
static void chip_damage(int x, int y) { rect_t c = chip_rect(x, y); damage(R(c.x - 30, c.y - 30, c.w + 60, c.h + 60)); }

static void parent_of(const char* p, char* out, int cap) {
    snprintf(out, (size_t)cap, "%s", p);
    char* s = strrchr(out, '/');
    if (s == out) out[1] = 0; else if (s) *s = 0;
}
static const char* name_of(const char* p) { const char* s = strrchr(p, '/'); return s && s[1] ? s + 1 : p; }

// a file handed to Terminal: its path at the prompt, as a Mac's Terminal does
static void type_path(const char* p) {
    char b[300];
    int n = strchr(p, ' ') ? snprintf(b, sizeof b, "\"%s\" ", p) : snprintf(b, sizeof b, "%s ", p);
    if (n > 0) sys_type(b, n < (int)sizeof b ? n : (int)sizeof b - 1);
}
// File Explorer there, with the file picked
static void show_in_finder(const char* p, int dir) {
    if (dir) { go_place(p); return; }
    char d[256];
    parent_of(p, d, sizeof d);
    go_place(d);
    for (int i = 0; i < nwin; i++) if (wins[i].app == A_FINDER) snprintf(wins[i].pick, sizeof wins[i].pick, "%s", name_of(p));
}
// 1: app took the file. Only that one file goes to it, and only because the user handed it over.
static int hand_to(int app, const char* p, int dir) {
    const char* k = file_kind(name_of(p), dir);
    char m[160];
    if (app == A_MUSIC && !strcmp(k, "music")) { open_app(A_MUSIC); player_file(p); return 1; }
    if (app == A_PHOTOS && !strcmp(k, "image")) { open_app(A_PHOTOS); photos_open(p); return 1; }
    if (app == A_FINDER) { show_in_finder(p, dir); return 1; }
    if (app == A_TERMINAL) { open_app(A_TERMINAL); type_path(p); return 1; }
    if (app == A_MUSIC || app == A_PHOTOS) {
        snprintf(m, sizeof m, "%s opens %s files only", APPS[app].label, app == A_MUSIC ? "MP3 and WAV" : "picture");
        isl_notice(app, name_of(p), m);
    }
    return 0;
}
static void shelf_open(int i) {
    const shelf_item_t* it = shelf_item(i);
    if (!it) return;
    if (it->gone) { isl_notice(A_FINDER, it->name, "It was moved or removed, so it can't be opened"); return; }
    const char* k = file_kind(it->name, it->dir);
    isl_kt = 0;
    if (!strcmp(k, "music")) hand_to(A_MUSIC, it->path, 0);
    else if (!strcmp(k, "image")) hand_to(A_PHOTOS, it->path, 0);
    else show_in_finder(it->path, it->dir);
    damage_all();
}
static void copy_into(const char* p, const char* dir) {
    char par[256];
    parent_of(p, par, sizeof par);
    if (!strcmp(par, dir) && fdrag.src == 0) return;   // put back where it was: nothing to do
    const char* one[1] = { p };
    if (copy_start(one, 1, dir)) { busy = 1; live_poll(); damage(isl_damage()); }
}
static void file_drop(int x, int y) {
    damage_all();
    // the island: keep it
    if (isl_shown() && (in_rect(isl_rect(isl_k), x, y) || in_rect(R(SW / 2 - 240, 0, 480, 40), x, y))) {
        if (fdrag.src == 0) {
            int r = shelf_add(fdrag.path);
            if (r < 0) isl_notice(A_FINDER, fdrag.name, shelf_count() >= SHELF_MAX ? "The shelf is full: hand something on first" : "It could not be kept");
            shelf_off = 0;
        }
        return;
    }
    // the dock: hand it to that app
    int it[A_COUNT], n = dock_items(it);
    int h = dock_hit(x, y, n);
    if (h >= 0 && h < n) { hand_to(it[h], fdrag.path, fdrag.dir); isl_kt = 0; return; }
    if (in_rect(dock_rect(), x, y)) return;
    // a window
    int wi = win_at(x, y);
    if (wi < 0) return;
    win_t* w = &wins[wi];
    char dir[256];
    if (w->app == A_FINDER && finder_drop_dir(w, win_body(w), x, y, dir, sizeof dir)) { copy_into(fdrag.path, dir); return; }
    if (w->app == A_TERMINAL || w->app == A_MUSIC || w->app == A_PHOTOS) { raise_win(w); hand_to(w->app, fdrag.path, fdrag.dir); }
}
static void file_drag_move(int x, int y) {
    if (!fdrag.armed) return;
    if (!fdrag.on) {
        int dx = x - fdrag.sx, dy = y - fdrag.sy;
        if (dx * dx + dy * dy < 36) return;
        fdrag.on = fdrag.moved = 1;
        shelf_pend = -1;
        damage_all();
    }
    chip_damage(mouse_x, mouse_y);
    chip_damage(x, y);
    // over a window: File Explorer shows where it would go
    int wi = win_at(x, y);
    if (wi >= 0) damage(win_body(&wins[wi]));
    damage(isl_damage());
}
static void file_drag_end(int x, int y) {
    if (!fdrag.armed) return;
    int was = fdrag.on;
    fdrag.armed = fdrag.on = 0;
    if (was) { chip_damage(x, y); file_drop(x, y); }
    else if (shelf_pend >= 0 && fdrag.src == 1) shelf_open(shelf_pend);
    shelf_pend = -1;
    damage(isl_damage());
}

static void key(char c) {
    unsigned k=(unsigned char)c;
    if (locked) {
        if (k>=127) return;
        lk_active = now_ms();
        if (lk_target < 1) {
            lock_wake();
            if (c == '\n' && !si.users) { unlock(); return; }
            if (c == '\n' || c == '\b') return;
        }
        if (lock_wait) return;
        if (c == '\n') lock_submit();
        else if (c == '\b') { if (pwn) pw[--pwn] = 0; }
        else if ((unsigned char)c >= 32 && pwn < 63) { pw[pwn++] = c; lock_bad = 0; }
        damage_all();
        return;
    }
    if (c == 27 && (menu_open >= 0 || overlay != OV_NONE)) {
        menu_open = -1; menu_hover = -1;
        overlay = OV_NONE; queryn = 0; query[0] = 0;
        damage_all();
        return;
    }
    if (k==PXK_CTRL_K) {
        menu_open=menu_hover=-1;
        if(overlay==OV_SPOT) { overlay=OV_NONE; damage_all(); }
        else menu_act(50);
        return;
    }
    if(menu_open>=0) { menu_key(k); return; }
    if(overlay==OV_CONTROL || overlay==OV_NOTIF) return;
    if (overlay == OV_SPOT || overlay == OV_LAUNCH) {
        int items[A_COUNT],n=app_results(items,overlay==OV_SPOT);
        int cols=overlay==OV_LAUNCH?PAD_COLS:1;
        if (c == '\n') {
            if(!n)return;
            int a=items[search_row<n?search_row:0];
            launch_result(a);
            return;
        }
        if (c == '\b') { search_row=0; if (queryn) query[--queryn] = 0; else { overlay = OV_NONE; } }
        else if (k>=32 && k<127 && queryn<60) { search_row=0; query[queryn++] = c; query[queryn] = 0; }
        else if (k==PXK_CTRL_A) { search_row=queryn=0; query[0]=0; }
        else if (n) {
            if(k==PXK_UP) search_row-=cols;
            if(k==PXK_DOWN) search_row+=cols;
            if(k==PXK_LEFT) --search_row;
            if(k==PXK_RIGHT||c=='\t') ++search_row;
            if(k==PXK_HOME)search_row=0;
            if(k==PXK_END)search_row=n-1;
            if(search_row<0)search_row=0;
            if(search_row>=n)search_row=n-1;
        }
        damage_all();
        return;
    }
    win_t* f = front();
    if(k==PXK_CTRL_TAB || k==PXK_CTRL_SHIFT_TAB) { cycle_window(k==PXK_CTRL_TAB?1:-1); return; }
    if(k==PXK_CTRL_N) { start_note(); return; }
    if(f && k==PXK_CTRL_W) { menu_act(12); return; }
    if(f && k==PXK_CTRL_M) { menu_act(40); return; }
    if(f && (k>=127 || c==27) && f->app!=A_NOTES && f->app!=A_CALENDAR &&
            f->app!=A_PHOTOS && f->app!=A_CALC && f->app!=A_BROWSER && f->app!=A_FINDER) return;
    if (f && app_key(f, c)) { damage(win_body(f)); return; }
    if (!f && k>32 && k<127) {
        overlay = OV_SPOT; queryn = search_row = 0;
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
    player_volume(P.volume);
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
    t_now = t_prev = now_ms();
    busy = 0;
    for (;;) {
        // after a quiet spell the first frame counts as one 60th of a second,
        // so a move starts from where it was; slow frames (an emulator) skip ahead
        uint64_t tn = now_ms();
        t_prev = busy ? t_now : tn - 16;
        t_now = tn;
        busy = 0;
        dock_step();
        wan_step();
        lock_step();
        fade_step();
        isl_step();
        rect_t web_body = R(0,0,0,0);
        int web_visible = 0;
        int audio_busy = 0;
        for (int i = 0; i < nwin; i++) {
            int visible = !locked && !wins[i].min && !wins[i].hide;
            if (wins[i].app==A_PHOTOS && photos_pump(win_body(&wins[i]),visible)) busy=1;
            if (visible && wins[i].app==A_CLOCK && clock_pump(win_body(&wins[i]))) busy=1;
            if (wins[i].app==A_MUSIC) audio_busy=player_pump(win_body(&wins[i]),visible);
            if (wins[i].app == A_BROWSER) {
                web_visible = visible;
                web_body = win_body(&wins[i]);
            }
            if (visible && wins[i].app == A_SETTINGS && wins[i].sub == 2 && gallery_step(&wins[i]))
                busy = 1;
        }
        int web_busy = browser_pump(web_body, web_visible);
        prog_poll();                                  // programs' windows (stage 73)
        prog_keys(front(), locked, overlay);
        prog_focus(front(), locked, overlay);
        if (copy_busy()) {
            copy_step(12);
            busy = 1;
            live_poll();
            damage(isl_damage());
            if (!copy_busy()) damage_all();   // File Explorer shows the new files
        }
        if (!rect_empty(dirty)) {
            rect_t d = dirty;
            // the island's glass shows what is behind it: redraw all of it, never a part
            if ((isl_shown() || locked) && !rect_empty(rect_and(d, isl_damage()))) d = rect_or(d, isl_damage());
            if (locked && lkp_shown && !rect_empty(rect_and(d, lkp_rect()))) d = rect_or(d, R(lkp_rect().x - 40, lkp_rect().y - 40, lkp_rect().w + 80, lkp_rect().h + 80));
            dirty = R(0, 0, 0, 0);
            render(d);
            show(d);
        }
        prog_after_frame(locked);
        uint64_t t = now_ms();
        uint32_t wait = next_tick > t ? (uint32_t)(next_tick - t) : 0;
        if (drag || slider_drag || photos_dragging()) wait = wait > 16 ? 16 : wait;
        if (web_busy && wait > 24) wait = 24;
        if (audio_busy && wait > 65) wait=65;
        if (busy) { uint32_t spent = (uint32_t)(t - t_now); wait = spent >= 15 ? 1 : wait > 15 - spent ? 15 - spent : wait; }
        int w = sys_wait(wait ? wait : 1);
        // F12 revokes screen ownership (EPERM) as well as input (EBADF).
        // A failed wait must never turn into a busy loop in the old desktop.
        if (w < 0) break;
        if (w > 0 && (w & (DESK_W_KEYS|DESK_W_PTR))) {
            px_desk_input_t batch={.keyboard=h_keys,.pointer=h_ptr};
#ifdef DESK_HOST
            px_ptr_ev_t moves[30];
            int mk=(w&DESK_W_KEYS)?sys_keys(batch.keys,sizeof batch.keys):0;
            int mp=(w&DESK_W_PTR)?sys_ptr(moves,30):0;
            if(mk<0 || mp<0)break;
            batch.nkeys=mk; batch.nmoves=mp;
            for(int i=0;i<mp;i++)batch.moves[i]=(px_desk_move_t){moves[i].dx,moves[i].dy,moves[i].buttons,0};
#else
            if (sys_desk(DESK_INPUT,&batch)<0) break;
#endif
            unsigned at=0;
            px_desk_move_t* ev=batch.moves;
            int nx = mouse_x, ny = mouse_y;
            for (unsigned i = 0; i < batch.nmoves; i++) {
                while (at<ev[i].keys_before && at<batch.nkeys) key(batch.keys[at++]);
                nx += ev[i].dx; ny -= ev[i].dy;
                if (nx < 0) nx = 0;
                if (ny < 0) ny = 0;
                if (nx > SW - 1) nx = SW - 1;
                if (ny > SH - 1) ny = SH - 1;
                int b = ev[i].buttons & 1;
                // inside the window of the program in front, the press is the program's
                if (prog_pointer(front(), nx, ny, ev[i].buttons & 7, locked, overlay) && b != buttons) {
                    move_cursor(nx, ny);
                    buttons = b;
                    continue;
                }
                if (b != buttons) {
                    if (!b && (drag || slider_drag || fdrag.armed)) pointer_move(nx,ny);
                    move_cursor(nx, ny);
                    if (b) click(nx, ny);
                    else {
                        player_drag(nx,1);
                        file_drag_end(nx, ny);
                        if (photos_dragging()) photo_motion(nx,ny,1);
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
            }
            // A button event may have moved the cursor earlier in this batch.
            if (batch.nmoves) hover_update();
            while (at<batch.nkeys) key(batch.keys[at++]);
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
            if (locked || (si.users && si.locked)) desk_copy("",0);
            memmove(cpu_hist, cpu_hist + 1, sizeof cpu_hist[0] * 39);
            cpu_hist[39] = (float)cpu_now();
            if (clock_tick()) {
                damage(R(0,0,SW,30)); damage(R(SW-340,30,340,200));
                if (locked || overlay==OV_LAUNCH) damage_all();
                else damage(dock_damage());
            }
            if(overlay==OV_LAUNCH && timer_length()) damage(launch_widget(2));
            damage(mbr_cpu);
            shelf_sync();
            { static int sr; if (++sr % 5 == 0) shelf_refresh(); }
            { static int sv = -1; if (sv != shelf_ver) { sv = shelf_ver; if (!locked) damage(isl_damage()); } }
            if (live_poll() || tm_end) {
                if (!locked) damage(isl_damage());
                else if (P.lockrow) damage(R(0, (int)live_row_y() - 10, SW, 50));
            }
            app_ticks_all();
            if (running(A_NOTES)) notes_tick();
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
            if (!locked && si.users && si.locked && !lock_wait) { curtain(2); lk_target = lk_e = 0; locked = 1; damage_all(); }
        }

    }
    return 0;
}
