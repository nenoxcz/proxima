// desk.h - Proxima's desktop (stage 68, Glass Hop): the design from Claude
// Design (the "OS UI-project" draft: lock screen, menu bar, dock, windows,
// Control Center, Launchpad, Search, notifications and the apps), drawn by
// one program. The kernel gives it the keys, the pointer and the screen;
// shapes are drawn with plutovg, text with stb_truetype and the Inter and
// JetBrains Mono fonts. What the apps show comes from the kernel (the
// console, the files, the cores, memory and network); apps that Proxima
// does not have yet say so.
#ifndef DESK_H
#define DESK_H
#include <stdint.h>
#include <stddef.h>
#include "plutovg.h"
#include "pxdesk.h"
#include "../proxima.h"

#define SW 1280
#define SH 800

typedef struct { int x, y, w, h; } rect_t;
static inline rect_t R(int x, int y, int w, int h) { rect_t r = { x, y, w, h }; return r; }
rect_t rect_and(rect_t a, rect_t b);
rect_t rect_or(rect_t a, rect_t b);
static inline int rect_empty(rect_t r) { return r.w <= 0 || r.h <= 0; }
static inline int in_rect(rect_t r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

// Colors: 0xAARRGGBB, not premultiplied
typedef uint32_t col_t;
#define RGBA(r, g, b, a) ((col_t)(((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b)))
#define RGB(r, g, b) RGBA(r, g, b, 255)
#define HEX(h) ((col_t)(0xFF000000u | (uint32_t)(h)))
static inline col_t with_alpha(col_t c, float a) { return (c & 0xFFFFFF) | ((uint32_t)(((c >> 24) & 255) * a + 0.5f) << 24); }
col_t mix(col_t a, col_t b, float t);

// --- gfx.c: the frame and drawing --------------------------------------------
extern uint32_t* fb;                  // the frame (premultiplied, opaque)
extern plutovg_surface_t* fb_surf;
extern plutovg_canvas_t* cv;
extern rect_t clip;                   // drawing stays inside
void gfx_init(void);
void clip_push(rect_t r);
void clip_pop(void);
void fill_rect(rect_t r, col_t c);
void fill_rrect(float x, float y, float w, float h, float r, col_t c);
void stroke_rrect(float x, float y, float w, float h, float r, float lw, col_t c);
void fill_circle(float cx, float cy, float r, col_t c);
void stroke_circle(float cx, float cy, float r, float lw, col_t c);
void grad_rrect(float x, float y, float w, float h, float r, col_t c0, col_t c1, float deg);
void glass_rrect(float x, float y, float w, float h, float r, col_t tint);   // blurred wallpaper + tint
void hairline_rrect(float x, float y, float w, float h, float r, col_t c);    // a 0.5 px border
void shadow(float x, float y, float w, float h, float r, float dy, float blur, float spread, col_t c);
void blit_surface(plutovg_surface_t* s, int x, int y);
void draw_scaled(plutovg_surface_t* s, float x, float y, float w, float h, float r);
void line_h(int x, int y, int w, col_t c);
void line_v(int x, int y, int h, col_t c);
void dim_rect(rect_t r, float a);
void spark(rect_t r, const float* v, int n, col_t c);
void round_clip(rect_t r, float radius);   // fill_rect keeps inside the rounded box
void round_clip_off(void);
void shadow_fit(float x, float y, float w, float h, int w0, int h0, float r, float dy, float blur, float spread, col_t c, float k);
plutovg_surface_t* snap_rect(rect_t r, float radius);
void draw_fit(plutovg_surface_t* s, float x, float y, float w, float h, float k);
uint32_t* keep_rect(rect_t r);                 // a copy of the frame there (inside the clip)
void fade_from(uint32_t* kept, rect_t r, float t);   // mix the frame back toward the copy (t = 1: new)

// the wallpaper, plain and blurred (glass, lock screen)
extern plutovg_surface_t* wall;
extern plutovg_surface_t* wall_glass;
extern plutovg_surface_t* wall_lock;
extern int wall_ver;                  // changes when the wallpaper is made again
void wall_build(void);

// --- text.c ------------------------------------------------------------------
enum { F_REG, F_MED, F_SEMI, F_BOLD, F_DISP, F_MONO, F_CLOCK, F_COUNT };
void text_init(void);
float text(int font, float size, float x, float y, col_t c, const char* s);         // y: top of the line box
float text_ls(int font, float size, float x, float y, col_t c, const char* s, float ls);
float text_w(int font, float size, const char* s);
float text_w_ls(int font, float size, const char* s, float ls);
float text_c(int font, float size, float cx, float y, col_t c, const char* s);      // centered at cx
float text_r(int font, float size, float rx, float y, col_t c, const char* s);      // right edge at rx
int text_fit(int font, float size, const char* s, float maxw, char* out, int cap);  // cut with "…"
int text_wrap(int font, float size, const char* s, float maxw, char lines[][128], int maxl);
// s as an alpha mask (w x h, 0..255), stretched tall by sy; the pen starts
// at x and the line box's top is y. Returns the width.
float text_mask(int font, float size, float sy, const char* s, uint8_t* m, int w, int h, float x, float y);
float text_mask_w(int font, float size, const char* s);
float font_asc(int font);                     // the ascent, in em
extern float text_mask_track;                 // text_mask's extra letter spacing, in em
void text_clock_face(const unsigned char* ttf);   // F_CLOCK in this font from now on
uint8_t* text_face_mask(const unsigned char* ttf, float size, const char* s, int* w, int* h);
void mask_draw(const uint8_t* m, int w, int h, int x, int y, col_t c);

// --- icons.c -----------------------------------------------------------------
void icon(const char* name, float x, float y, float size, float stroke, col_t c);    // x, y: top left
void app_glyph(const char* name, float x, float y, float size);                    // white, 58% box
void app_icon(int app, float x, float y, float size, float radius);                // the colored tile

// --- the system (sys.c) -------------------------------------------------------
extern long h_keys, h_ptr, h_scr;
extern px_desk_info_t si;
long sys_desk(long op, void* arg);
int sys_init(void);
void sys_present(rect_t r);
void sys_info(void);
int sys_procs(px_desk_proc_t* out, int max);
void sys_type(const char* s, int n);
int sys_wait(uint32_t timeout_ms);
int sys_keys(char* out, int max);
int sys_ptr(px_ptr_ev_t* out, int max);
void sys_text_pull(void);            // new console lines into the terminal scrollback
void sys_cur_line(char* out, int cap);
uint64_t now_ms(void);
void local_time(int* y, int* mo, int* d, int* wd, int* h, int* mi);

// --- the console scrollback (Terminal) -------------------------------------------
#define TLINES 600
extern char tl[TLINES][160];
extern int tl_n;                     // lines kept (the newest last)
extern int tl_ver;                   // changes when a line comes

// --- apps and the shell (shell.c, apps.c) ---------------------------------------
enum { A_LAUNCHER, A_FINDER, A_BROWSER, A_LOGOS, A_STUDIO, A_MODELS, A_MONITOR, A_TERMINAL, A_SETTINGS, A_ASCII, A_COUNT };
typedef struct {
    const char* key;
    const char* label;
    col_t g0, g1;
    const char* glyph;
    int w, h;
} appmeta_t;
extern const appmeta_t APPS[A_COUNT];

typedef struct {
    int theme;        // 0 dark, 1 light
    int tone;         // 0 frost, 1 tint, 2 solid
    int dock;         // 0 dock, 1 bar, 2 rail
    int chrome;       // 0 mac (left), 1 win (right)
    int icons;        // 0 squircle, 1 rounded, 2 circle
    int wall;         // 0 the picture, 1 the gradient
    int bright;       // 20..100
    int focus;        // notifications quiet
    int tz;           // minutes east of UTC
    int lockclk;      // 0 the big clock, 1 compact (stage 70)
    int motion;       // 0 animations, 1 reduce motion
    int palette;      // 0 the design's blue, 1 teal on Nord greys (after CachyOS's look)
    int lockface;     // the lock clock's face, LOCK_FACES[] (stage 71)
    int lockrow;      // 1: the live row under the lock clock
    int island;       // 0 always there, 1 only while something is live, 2 off
} prefs_t;
extern prefs_t P;
void prefs_load(void);
void prefs_save(void);

// the design's tokens for the theme in use
typedef struct {
    col_t accent, accent_soft, text, muted, faint, surface, surface2, surface3, hairline, hairline_soft;
    col_t glass_bg, glass_strong, glass_border, window_bg, titlebar, window_border, menubar_bg, menubar_text;
    col_t dock_bg, dock_border, track;
} theme_t;
extern theme_t T;
void theme_apply(void);

extern uint32_t frame_us;             // the last frame's drawing time
void damage(rect_t r);               // redraw this part
void damage_all(void);
void open_app(int app);
void notify(int app, const char* title, const char* body);

// a window's body: draw, click, keys (apps.c)
typedef struct win {
    int app, x, y, w, h, z, min, max;
    int id;
    // app state
    int scroll, sel, sub;
    char path[256];
    char pick[96];
    int look;                        // a quick look is open
    char lookbuf[4096];
    int lookn;
    plutovg_surface_t* lookimg;
    int taps; uint64_t tapt[5];
    int hide;                        // being moved about by an animation
} win_t;
rect_t win_body(win_t* w);
void app_draw(win_t* w, rect_t body, int focused);
int app_click(win_t* w, rect_t body, int x, int y, int down);   // 1: handled
int app_key(win_t* w, char c);                                   // 1: handled
void app_tick(win_t* w, rect_t body);                            // once a second
void app_close(win_t* w);
extern int mouse_x, mouse_y;

// widgets shared by the shell and the apps
void seg(float x, float y, const char** opts, int n, int on, rect_t* hit);
void toggle(float x, float y, int on);
void button_soft(float x, float y, const char* label, rect_t* hit);
void button_primary(float x, float y, float h, const char* label, const char* ic, rect_t* hit, float alpha);
void blank_state(rect_t r, const char* t, const char* d);
#endif
