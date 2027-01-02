// gfx.c - the frame, clipping, shapes, glass and shadows
#include <math.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include "desk.h"
#include "lock.h"
#include "src/webp/decode.h"
#include <setjmp.h>
#include "jpeglib.h"

uint32_t* fb;
plutovg_surface_t* fb_surf;
plutovg_canvas_t* cv;
rect_t clip;
static rect_t clips[16];
static int nclip;

rect_t rect_and(rect_t a, rect_t b) {
    int x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
    int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    rect_t r = { x0, y0, x1 - x0, y1 - y0 };
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

rect_t rect_or(rect_t a, rect_t b) {
    if (rect_empty(a)) return b;
    if (rect_empty(b)) return a;
    int x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y;
    int x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return R(x0, y0, x1 - x0, y1 - y0);
}

col_t mix(col_t a, col_t b, float t) {
    uint32_t o = 0;
    for (int s = 0; s < 32; s += 8) {
        float x = ((a >> s) & 255) * (1 - t) + ((b >> s) & 255) * t;
        o |= (uint32_t)(x + 0.5f) << s;
    }
    return o;
}

void gfx_init(void) {
    fb = (uint32_t*)aligned_alloc(64, (size_t)SW * SH * 4);
    memset(fb, 0, (size_t)SW * SH * 4);
    fb_surf = plutovg_surface_create_for_data((unsigned char*)fb, SW, SH, SW * 4);
    cv = plutovg_canvas_create(fb_surf);
    clip = R(0, 0, SW, SH);
    nclip = 0;
}

void clip_push(rect_t r) {
    if (nclip < 16) clips[nclip++] = clip;
    clip = rect_and(clip, r);
    plutovg_canvas_save(cv);
    plutovg_canvas_clip_rect(cv, (float)clip.x, (float)clip.y, (float)clip.w, (float)clip.h);
}

void clip_pop(void) {
    if (nclip > 0) clip = clips[--nclip];
    plutovg_canvas_restore(cv);
}

static void set_col(col_t c) {
    plutovg_canvas_set_rgba(cv, ((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f);
}

// premultiplied: d = s + d * (1 - a)
static inline uint32_t over(uint32_t d, uint32_t sr, uint32_t sg, uint32_t sb, uint32_t a) {
    uint32_t ia = 255 - a;
    uint32_t r = (sr * a + ((d >> 16) & 255) * ia + 127) / 255;
    uint32_t g = (sg * a + ((d >> 8) & 255) * ia + 127) / 255;
    uint32_t b = (sb * a + (d & 255) * ia + 127) / 255;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

// A rounded clip for the plain fills (a window's corners): rows near the top
// and the bottom of rc lose what is outside its corners, edge pixels blended
static rect_t rc;
static float rc_r;
static int rc_on;
void round_clip(rect_t r, float radius) { rc = r; rc_r = radius; rc_on = radius > 0; }
void round_clip_off(void) { rc_on = 0; }
// the cover of pixel x on row y by the rounded box (0..256), for the corner rows
static inline int rc_cover(int x, int y) {
    float r = rc_r, cx, cy;
    if (y < rc.y + r) cy = rc.y + r; else if (y >= rc.y + rc.h - r) cy = rc.y + rc.h - r; else return 256;
    if (x < rc.x + r) cx = rc.x + r; else if (x >= rc.x + rc.w - r) cx = rc.x + rc.w - r; else return 256;
    float dx = x + 0.5f - cx, dy = y + 0.5f - cy, d = sqrtf(dx * dx + dy * dy);
    float v = r - d + 0.5f;
    return v <= 0 ? 0 : v >= 1 ? 256 : (int)(v * 256);
}

void fill_rect(rect_t r, col_t c) {
    r = rect_and(r, clip);
    if (rc_on) r = rect_and(r, rc);
    if (rect_empty(r)) return;
    uint32_t a = c >> 24, cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
    if (!a) return;
    int ir = rc_on ? (int)ceilf(rc_r) : 0;
    for (int y = r.y; y < r.y + r.h; y++) {
        uint32_t* p = fb + (size_t)y * SW + r.x;
        if (ir && (y < rc.y + ir || y >= rc.y + rc.h - ir)) {
            for (int x = 0; x < r.w; x++) {
                int k = rc_cover(r.x + x, y);
                if (!k) continue;
                uint32_t aa = a * (uint32_t)k >> 8;
                if (aa) p[x] = over(p[x], cr, cg, cb, aa);
            }
            continue;
        }
        if (a == 255) { for (int x = 0; x < r.w; x++) p[x] = 0xFF000000u | (c & 0xFFFFFF); continue; }
        for (int x = 0; x < r.w; x++) p[x] = over(p[x], cr, cg, cb, a);
    }
}

void dim_rect(rect_t r, float a) {
    r = rect_and(r, clip);
    if (rect_empty(r) || a <= 0) return;
    uint32_t k = (uint32_t)((1 - a) * 256);
    for (int y = r.y; y < r.y + r.h; y++) {
        uint32_t* p = fb + (size_t)y * SW + r.x;
        for (int x = 0; x < r.w; x++) {
            uint32_t d = p[x];
            p[x] = 0xFF000000u | ((((d >> 16) & 255) * k >> 8) << 16) | ((((d >> 8) & 255) * k >> 8) << 8) | ((d & 255) * k >> 8);
        }
    }
}

void line_h(int x, int y, int w, col_t c) { fill_rect(R(x, y, w, 1), c); }
void line_v(int x, int y, int h, col_t c) { fill_rect(R(x, y, 1, h), c); }

void fill_rrect(float x, float y, float w, float h, float r, col_t c) {
    if (w <= 0 || h <= 0 || !(c >> 24)) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0 && x == (int)x && y == (int)y && w == (int)w && h == (int)h) { fill_rect(R((int)x, (int)y, (int)w, (int)h), c); return; }
    plutovg_canvas_new_path(cv);
    plutovg_canvas_round_rect(cv, x, y, w, h, r, r);
    set_col(c);
    plutovg_canvas_fill(cv);
}

void stroke_rrect(float x, float y, float w, float h, float r, float lw, col_t c) {
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    plutovg_canvas_new_path(cv);
    plutovg_canvas_round_rect(cv, x, y, w, h, r, r);
    set_col(c);
    plutovg_canvas_set_line_width(cv, lw);
    plutovg_canvas_stroke(cv);
}

// CSS's 0.5px border: a 1 px line at half the alpha, inside the box
void hairline_rrect(float x, float y, float w, float h, float r, col_t c) {
    stroke_rrect(x + 0.5f, y + 0.5f, w - 1, h - 1, r > 0.5f ? r - 0.5f : 0, 1.0f, with_alpha(c, 0.6f));
}

void fill_circle(float cx, float cy, float r, col_t c) {
    plutovg_canvas_new_path(cv);
    plutovg_canvas_circle(cv, cx, cy, r);
    set_col(c);
    plutovg_canvas_fill(cv);
}

void stroke_circle(float cx, float cy, float r, float lw, col_t c) {
    plutovg_canvas_new_path(cv);
    plutovg_canvas_circle(cv, cx, cy, r);
    set_col(c);
    plutovg_canvas_set_line_width(cv, lw);
    plutovg_canvas_stroke(cv);
}

// stage 76: part of a circle, from angle a0 to a1 (radians, clockwise from the right)
void stroke_arc(float cx, float cy, float r, float a0, float a1, float lw, col_t c) {
    plutovg_canvas_new_path(cv);
    plutovg_canvas_arc(cv, cx, cy, r, a0, a1, 0);
    set_col(c);
    plutovg_canvas_set_line_width(cv, lw);
    plutovg_canvas_stroke(cv);
}

static plutovg_color_t pc(col_t c) {
    plutovg_color_t o = { ((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f };
    return o;
}

// CSS linear-gradient(deg, c0, c1) over the box
void grad_rrect(float x, float y, float w, float h, float r, col_t c0, col_t c1, float deg) {
    float a = (deg - 90) * (float)M_PI / 180.f;
    float dx = cosf(a), dy = sinf(a);
    float half = (fabsf(w * dx) + fabsf(h * dy)) / 2;
    float cx = x + w / 2, cy = y + h / 2;
    plutovg_gradient_stop_t st[2] = { { 0, pc(c0) }, { 1, pc(c1) } };
    plutovg_canvas_set_linear_gradient(cv, cx - dx * half, cy - dy * half, cx + dx * half, cy + dy * half,
                                       PLUTOVG_SPREAD_METHOD_PAD, st, 2, NULL);
    plutovg_canvas_new_path(cv);
    if (r > w / 2) r = w / 2;
    plutovg_canvas_round_rect(cv, x, y, w, h, r, r);
    plutovg_canvas_fill(cv);
}

// Glass: what is behind is the blurred wallpaper (windows under a window
// are not blurred in: the design's windows are 82% opaque anyway)
void glass_rrect(float x, float y, float w, float h, float r, col_t tint) {
    if (P.tone != 2 || (tint >> 24) < 250) {
        plutovg_canvas_set_texture(cv, wall_glass, PLUTOVG_TEXTURE_TYPE_PLAIN, 1.0f, NULL);
        plutovg_canvas_new_path(cv);
        plutovg_canvas_round_rect(cv, x, y, w, h, r, r);
        plutovg_canvas_fill(cv);
    }
    fill_rrect(x, y, w, h, r, tint);
}

void blit_surface(plutovg_surface_t* s, int x, int y) {
    int w = plutovg_surface_get_width(s), h = plutovg_surface_get_height(s), st = plutovg_surface_get_stride(s) / 4;
    const uint32_t* d = (const uint32_t*)plutovg_surface_get_data(s);
    rect_t r = rect_and(R(x, y, w, h), clip);
    for (int yy = r.y; yy < r.y + r.h; yy++)
        memcpy(fb + (size_t)yy * SW + r.x, d + (size_t)(yy - y) * st + (r.x - x), (size_t)r.w * 4);
}

// a picture scaled into a box (bilinear), with rounded corners
void draw_scaled(plutovg_surface_t* s, float x, float y, float w, float h, float r) {
    int sw = plutovg_surface_get_width(s), sh = plutovg_surface_get_height(s);
    plutovg_matrix_t m;
    plutovg_matrix_init_translate(&m, x, y);
    plutovg_matrix_scale(&m, w / sw, h / sh);
    plutovg_canvas_set_texture(cv, s, PLUTOVG_TEXTURE_TYPE_PLAIN, 1.0f, &m);
    plutovg_canvas_new_path(cv);
    plutovg_canvas_round_rect(cv, x, y, w, h, r, r);
    plutovg_canvas_fill(cv);
}

// --- Shadows ------------------------------------------------------------------
// box-shadow: 0 dy blur spread c, outside the box only. The blurred shape
// is made once per size at a quarter of the resolution and kept.
typedef struct { int w, h, r, blur, spread, mw, mh, ext; uint8_t* m; unsigned use; } shad_t;
static shad_t sc[24];
static unsigned suse;

static void box_blur(uint8_t* m, int w, int h, int r) {
    if (r < 1) return;
    uint8_t* t = malloc((size_t)(w > h ? w : h));
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < h; y++) {            // rows
            uint8_t* row = m + (size_t)y * w;
            int sum = 0;
            for (int i = -r; i <= r; i++) sum += row[i < 0 ? 0 : i >= w ? w - 1 : i];
            for (int x = 0; x < w; x++) {
                t[x] = (uint8_t)(sum / (2 * r + 1));
                int a = x - r, b = x + r + 1;
                sum += row[b >= w ? w - 1 : b] - row[a < 0 ? 0 : a];
            }
            memcpy(row, t, (size_t)w);
        }
        for (int x = 0; x < w; x++) {            // columns
            int sum = 0;
            for (int i = -r; i <= r; i++) sum += m[(size_t)(i < 0 ? 0 : i >= h ? h - 1 : i) * w + x];
            for (int y = 0; y < h; y++) {
                t[y] = (uint8_t)(sum / (2 * r + 1));
                int a = y - r, b = y + r + 1;
                sum += m[(size_t)(b >= h ? h - 1 : b) * w + x] - m[(size_t)(a < 0 ? 0 : a) * w + x];
            }
            for (int y = 0; y < h; y++) m[(size_t)y * w + x] = t[y];
        }
    }
    free(t);
}

static shad_t* shadow_mask(int w, int h, int r, int blur, int spread) {
    shad_t* free_s = &sc[0];
    for (int i = 0; i < 24; i++) {
        shad_t* s = &sc[i];
        if (s->m && s->w == w && s->h == h && s->r == r && s->blur == blur && s->spread == spread) { s->use = ++suse; return s; }
        if (s->use < free_s->use) free_s = s;
    }
    shad_t* s = free_s;
    free(s->m);
    s->w = w; s->h = h; s->r = r; s->blur = blur; s->spread = spread;
    s->ext = blur + (spread > 0 ? spread : 0) + 4;
    s->mw = (w + 2 * s->ext) / 4 + 2;
    s->mh = (h + 2 * s->ext) / 4 + 2;
    s->m = calloc((size_t)s->mw * s->mh, 1);
    // the shape (box grown by spread) at quarter size, drawn with plutovg
    plutovg_surface_t* tmp = plutovg_surface_create(s->mw, s->mh);
    plutovg_canvas_t* c = plutovg_canvas_create(tmp);
    float q = 0.25f, rr = r + spread > 0 ? (r + spread) * q : 0;
    plutovg_canvas_round_rect(c, (s->ext - spread) * q, (s->ext - spread) * q, (w + 2 * spread) * q, (h + 2 * spread) * q, rr, rr);
    plutovg_canvas_set_rgba(c, 0, 0, 0, 1);
    plutovg_canvas_fill(c);
    const uint32_t* d = (const uint32_t*)plutovg_surface_get_data(tmp);
    int st = plutovg_surface_get_stride(tmp) / 4;
    for (int y = 0; y < s->mh; y++)
        for (int x = 0; x < s->mw; x++) s->m[(size_t)y * s->mw + x] = (uint8_t)(d[(size_t)y * st + x] >> 24);
    plutovg_canvas_destroy(c);
    plutovg_surface_destroy(tmp);
    box_blur(s->m, s->mw, s->mh, (int)(blur / 8.0f + 0.5f));
    s->use = ++suse;
    return s;
}

void shadow(float fx, float fy, float fw, float fh, float r, float dy, float blur, float spread, col_t c) {
    int x = (int)fx, y = (int)fy, w = (int)fw, h = (int)fh;
    shad_t* s = shadow_mask(w, h, (int)r, (int)blur, (int)spread);
    int ox = x - s->ext, oy = y + (int)dy - s->ext;
    rect_t all = rect_and(R(ox, oy, w + 2 * s->ext, h + 2 * s->ext), clip);
    if (rect_empty(all)) return;
    uint32_t ca = c >> 24, cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
    int ir = (int)r;
    for (int yy = all.y; yy < all.y + all.h; yy++) {
        int inside_y = yy >= y && yy < y + h;
        int corner_y = yy < y + ir || yy >= y + h - ir;
        float my = (yy - oy) / 4.0f - 0.5f;
        int my0 = (int)floorf(my);
        float fyy = my - my0;
        if (my0 < 0) { my0 = 0; fyy = 0; }
        if (my0 >= s->mh - 1) { my0 = s->mh - 2; fyy = 1; }
        const uint8_t* r0 = s->m + (size_t)my0 * s->mw;
        const uint8_t* r1 = r0 + s->mw;
        uint32_t* p = fb + (size_t)yy * SW;
        for (int xx = all.x; xx < all.x + all.w; xx++) {
            if (inside_y && xx >= x && xx < x + w) {
                int l = corner_y ? x + ir : x, e = corner_y ? x + w - ir : x + w;
                if (xx >= l && xx < e) { xx = e - 1; continue; }
                // a corner: CSS paints no shadow inside the rounded box
                int cx = xx < x + ir ? x + ir : x + w - ir - 1, cy = yy < y + ir ? y + ir : y + h - ir - 1;
                int ddx = xx - cx, ddy = yy - cy;
                if (ddx * ddx + ddy * ddy <= ir * ir) continue;
            }
            float mx = (xx - ox) / 4.0f - 0.5f;
            int mx0 = (int)floorf(mx);
            float fxx = mx - mx0;
            if (mx0 < 0) { mx0 = 0; fxx = 0; }
            if (mx0 >= s->mw - 1) { mx0 = s->mw - 2; fxx = 1; }
            float v = (r0[mx0] * (1 - fxx) + r0[mx0 + 1] * fxx) * (1 - fyy) + (r1[mx0] * (1 - fxx) + r1[mx0 + 1] * fxx) * fyy;
            uint32_t a = (uint32_t)(v * ca / 255.0f + 0.5f);
            if (a) p[xx] = over(p[xx], cr, cg, cb, a);
        }
    }
}

// a line chart like the design's: an area at 12% and a 1.5 px line
void spark(rect_t r, const float* v, int n, col_t c) {
    if (n < 2) return;
    plutovg_canvas_new_path(cv);
    plutovg_canvas_move_to(cv, (float)r.x, (float)(r.y + r.h));
    for (int i = 0; i < n; i++) plutovg_canvas_line_to(cv, r.x + (float)i * r.w / (n - 1), r.y + r.h - v[i] / 100.f * r.h);
    plutovg_canvas_line_to(cv, (float)(r.x + r.w), (float)(r.y + r.h));
    plutovg_canvas_close_path(cv);
    set_col(with_alpha(c, 0.12f));
    plutovg_canvas_fill(cv);
    plutovg_canvas_new_path(cv);
    for (int i = 0; i < n; i++) {
        float px = r.x + (float)i * r.w / (n - 1), py = r.y + r.h - v[i] / 100.f * r.h;
        if (i) plutovg_canvas_line_to(cv, px, py); else plutovg_canvas_move_to(cv, px, py);
    }
    set_col(c);
    plutovg_canvas_set_line_width(cv, 1.5f);
    plutovg_canvas_set_line_join(cv, PLUTOVG_LINE_JOIN_ROUND);
    plutovg_canvas_stroke(cv);
}

// --- The wallpaper ---------------------------------------------------------------
plutovg_surface_t* wall;
plutovg_surface_t* wall_glass;
plutovg_surface_t* wall_scene;
plutovg_surface_t* wall_lock;
int wall_ver;
extern const unsigned char wall_jpg[];
extern const unsigned int wall_jpg_len;

// The design's own gradient wallpaper (.wall-default)
static void wall_gradient(plutovg_surface_t* s) {
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    int dark = P.theme == 0;
    plutovg_gradient_stop_t lin[3];
    if (dark) { lin[0] = (plutovg_gradient_stop_t){ 0, pc(HEX(0x1a1530)) }; lin[1] = (plutovg_gradient_stop_t){ 0.45f, pc(HEX(0x11131f)) }; lin[2] = (plutovg_gradient_stop_t){ 1, pc(HEX(0x0c0e16)) }; }
    else { lin[0] = (plutovg_gradient_stop_t){ 0, pc(HEX(0xe7eef8)) }; lin[1] = (plutovg_gradient_stop_t){ 0.5f, pc(HEX(0xdde6f2)) }; lin[2] = (plutovg_gradient_stop_t){ 1, pc(HEX(0xd3dded)) }; }
    float a = (165 - 90) * (float)M_PI / 180.f, dx = cosf(a), dy = sinf(a), half = (fabsf(SW * dx) + fabsf(SH * dy)) / 2;
    plutovg_canvas_set_linear_gradient(c, SW / 2 - dx * half, SH / 2 - dy * half, SW / 2 + dx * half, SH / 2 + dy * half, PLUTOVG_SPREAD_METHOD_PAD, lin, 3, NULL);
    plutovg_canvas_fill_rect(c, 0, 0, SW, SH);
    // radial-gradient(W% H% at X% Y%, color, transparent P%)
    struct { float w, h, x, y; col_t c; float stop; } rg[2][3] = {
        { { .7f, .55f, .18f, .08f, RGBA(124, 92, 255, 107), .60f }, { .6f, .5f, .88f, .22f, RGBA(41, 151, 255, 102), .62f }, { .8f, .7f, .7f, 1.0f, RGBA(16, 60, 120, 140), .65f } },
        { { .7f, .55f, .14f, .06f, RGBA(120, 170, 255, 140), .60f }, { .6f, .5f, .90f, .18f, RGBA(180, 200, 255, 153), .62f }, { .9f, .8f, .75f, 1.0f, RGBA(150, 190, 235, 153), .66f } },
    };
    for (int i = 2; i >= 0; i--) {
        float rx = rg[!dark][i].w * SW, ry = rg[!dark][i].h * SH;
        plutovg_matrix_t m;
        plutovg_matrix_init_translate(&m, rg[!dark][i].x * SW, rg[!dark][i].y * SH);
        plutovg_matrix_scale(&m, 1, ry / rx);
        col_t cc = rg[!dark][i].c;
        plutovg_gradient_stop_t st[2] = { { 0, pc(cc) }, { rg[!dark][i].stop, pc(cc & 0xFFFFFF) } };
        plutovg_canvas_set_radial_gradient(c, 0, 0, rx, 0, 0, 0, PLUTOVG_SPREAD_METHOD_PAD, st, 2, &m);
        plutovg_canvas_fill_rect(c, 0, 0, SW, SH);
    }
    plutovg_canvas_destroy(c);
}

// .wall-scrim over the picture
static void scrim(plutovg_surface_t* s) {
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_gradient_stop_t d[3] = { { 0, pc(RGBA(0, 0, 0, 46)) }, { .3f, pc(RGBA(0, 0, 0, 13)) }, { 1, pc(RGBA(0, 0, 0, 71)) } };
    plutovg_gradient_stop_t l[3] = { { 0, pc(RGBA(0, 0, 0, 26)) }, { .22f, pc(RGBA(0, 0, 0, 0)) }, { 1, pc(RGBA(0, 0, 0, 15)) } };
    plutovg_canvas_set_linear_gradient(c, 0, 0, 0, SH, PLUTOVG_SPREAD_METHOD_PAD, P.theme ? l : d, 3, NULL);
    plutovg_canvas_fill_rect(c, 0, 0, SW, SH);
    plutovg_canvas_destroy(c);
}

// blur(px) saturate(%): at a quarter of the size (box blur, three passes),
// then back up with bilinear filtering
static plutovg_surface_t* blurred(plutovg_surface_t* src, float px, float sat) {
    const int q = 4, w = SW / q, h = SH / q;
    const uint32_t* s = (const uint32_t*)plutovg_surface_get_data(src);
    uint8_t* ch[3];
    for (int k = 0; k < 3; k++) ch[k] = malloc((size_t)w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t acc[3] = { 0, 0, 0 };
            for (int dy = 0; dy < q; dy++)
                for (int dx = 0; dx < q; dx++) {
                    uint32_t p = s[(size_t)(y * q + dy) * SW + x * q + dx];
                    acc[0] += (p >> 16) & 255; acc[1] += (p >> 8) & 255; acc[2] += p & 255;
                }
            for (int k = 0; k < 3; k++) ch[k][(size_t)y * w + x] = (uint8_t)(acc[k] / (q * q));
        }
    int r = (int)(px / 2 / q + 0.5f);      // sigma = blur / 2
    for (int k = 0; k < 3; k++) box_blur(ch[k], w, h, r);
    plutovg_surface_t* out = plutovg_surface_create(SW, SH);
    uint32_t* o = (uint32_t*)plutovg_surface_get_data(out);
    for (int y = 0; y < SH; y++) {
        float fy = (y + 0.5f) / q - 0.5f;
        int y0 = (int)floorf(fy);
        float ty = fy - y0;
        if (y0 < 0) { y0 = 0; ty = 0; }
        if (y0 >= h - 1) { y0 = h - 2; ty = 1; }
        for (int x = 0; x < SW; x++) {
            float fx = (x + 0.5f) / q - 0.5f;
            int x0 = (int)floorf(fx);
            float tx = fx - x0;
            if (x0 < 0) { x0 = 0; tx = 0; }
            if (x0 >= w - 1) { x0 = w - 2; tx = 1; }
            float v[3];
            for (int k = 0; k < 3; k++) {
                const uint8_t* a = ch[k] + (size_t)y0 * w + x0;
                v[k] = (a[0] * (1 - tx) + a[1] * tx) * (1 - ty) + (a[w] * (1 - tx) + a[w + 1] * tx) * ty;
            }
            // saturate() as CSS defines it (the filter's luminance weights)
            float L = 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2];
            uint32_t px3[3];
            for (int k = 0; k < 3; k++) {
                float c = L + (v[k] - L) * sat;
                px3[k] = c < 0 ? 0 : c > 255 ? 255 : (uint32_t)(c + 0.5f);
            }
            o[(size_t)y * SW + x] = 0xFF000000u | (px3[0] << 16) | (px3[1] << 8) | px3[2];
        }
    }
    for (int k = 0; k < 3; k++) free(ch[k]);
    return out;
}

// Keep the selected image on the Proxima disk, beside the desktop preferences.
// Read and decode before replacing the previous image.
static const char* wall_store_path(void) {
#ifdef DESK_HOST
    return "desk.wall";
#else
    struct stat st;
    if (stat("/APPS/PROXIMA.DESKTOP", &st) == 0 && S_ISDIR(st.st_mode))
        return "/APPS/PROXIMA.DESKTOP/WALL.IMG";
    return "/DESK.WAL";
#endif
}
static unsigned char* wall_read(const char* path, int* len) {
    struct stat st;
    if (stat(path, &st) || st.st_size <= 0 || st.st_size > 24*1024*1024) return NULL;
    long n = st.st_size;
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char* data = malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) { free(data); fclose(f); return NULL; }
    fclose(f);
    *len = (int)n;
    return data;
}
// Decode the supplied camera JPEG directly from its file. A 200 MP image
// must never expand into a full BGRA frame in the desktop's address space.
static uint32_t exif_number(const uint8_t* data, int len, int little) {
    uint32_t value=0;
    for (int i=0;i<len;i++) value=(value<<8) | data[little ? len-1-i : i];
    return value;
}
static int exif_rotation(jpeg_saved_marker_ptr marker) {
    for (;marker;marker=marker->next) {
        if (marker->data_length<16 || memcmp(marker->data,"Exif\0\0",6)) continue;
        const uint8_t* p=marker->data+6;
        uint32_t n=marker->data_length-6;
        int le=p[0]=='I' && p[1]=='I';
        if (!le && !(p[0]=='M' && p[1]=='M')) continue;
        uint32_t at=exif_number(p+4,4,le);
        if (at>n-2) continue;
        uint32_t count=exif_number(p+at,2,le);
        at+=2;
        for (uint32_t i=0;i<count && n-at>=12;i++,at+=12) {
            if (exif_number(p+at,2,le)!=0x112 || exif_number(p+at+2,2,le)!=3 ||
                exif_number(p+at+4,4,le)!=1) continue;
            int v=exif_number(p+at+8,2,le);
            return v>=1 && v<=8 ? v : 1;
        }
    }
    return 1;
}
typedef struct {
    struct jpeg_error_mgr error;
    jmp_buf recover;
    struct jpeg_decompress_struct decoder;
    plutovg_surface_t* surface;
} jpeg_job_t;
static void jpeg_fail(j_common_ptr state) {
    jpeg_job_t* job=(jpeg_job_t*)state->err;
    longjmp(job->recover,1);
}
static plutovg_surface_t* read_jpeg(const unsigned char* data,int n,int thumb) {
    jpeg_job_t* j=calloc(1,sizeof(*j));
    if (!j) return NULL;
    struct jpeg_decompress_struct* d=&j->decoder;
    d->err=jpeg_std_error(&j->error);
    j->error.error_exit=jpeg_fail;
    if (setjmp(j->recover)) {
        if (j->surface) plutovg_surface_destroy(j->surface);
        jpeg_destroy_decompress(d);
        free(j);
        return NULL;
    }
    jpeg_create_decompress(d);
    jpeg_mem_src(d,data,n);
    jpeg_save_markers(d,JPEG_APP0+1,65535);
    if (jpeg_read_header(d,TRUE)!=JPEG_HEADER_OK) longjmp(j->recover,1);
    int orientation=exif_rotation(d->marker_list), swap=orientation>=5;
    uint64_t pixels=(uint64_t)d->image_width*d->image_height;
    if (pixels>210000000 || (jpeg_has_multiple_scans(d) && pixels>16000000)) longjmp(j->recover,1);
    unsigned ow=swap?d->image_height:d->image_width, oh=swap?d->image_width:d->image_height;
    d->scale_num=1;
    d->scale_denom=1;
    // For the wallpaper do the final area average directly from the original
    // samples when possible. Bound the intermediate BGRA surface to 64 MB.
    // A 200 MP photo uses a 1/4 IDCT, retaining about 12.5 MP for the crop.
    if (thumb) {
        while (d->scale_denom<8 && ow>=600*d->scale_denom && oh>=400*d->scale_denom)
            d->scale_denom*=2;
    } else {
        while (d->scale_denom<8 && pixels>16000000ULL*d->scale_denom*d->scale_denom)
            d->scale_denom*=2;
    }
    jpeg_calc_output_dimensions(d);
    if ((uint64_t)d->output_width*d->output_height > 16000000) longjmp(j->recover,1);
    d->out_color_space=JCS_EXT_BGRA;
    jpeg_start_decompress(d);
    int w=d->output_width,h=d->output_height,dw=swap?h:w;
    j->surface=plutovg_surface_create(dw,swap?w:h);
    if (!j->surface) longjmp(j->recover,1);
    uint32_t* out=(uint32_t*)plutovg_surface_get_data(j->surface);
    JSAMPARRAY scan=(*d->mem->alloc_sarray)((j_common_ptr)d,JPOOL_IMAGE,4*w,1);
    while (d->output_scanline<d->output_height) {
        int y=d->output_scanline;
        if (jpeg_read_scanlines(d,scan,1)!=1) longjmp(j->recover,1);
        const uint32_t* row=(const uint32_t*)scan[0];
        if (orientation==1) { memcpy(out+(size_t)y*dw,row,(size_t)w*4); continue; }
        for (int x=0;x<w;x++) {
            int u=(orientation==2 || orientation==3 || orientation==7 || orientation==8)?w-1-x:x;
            int v=(orientation==3 || orientation==4 || orientation==6 || orientation==7)?h-1-y:y;
            out[swap ? (size_t)u*dw+v : (size_t)v*dw+u]=row[x];
        }
    }
    jpeg_finish_decompress(d);
    jpeg_destroy_decompress(d);
    plutovg_surface_t* image=j->surface;
    free(j);
    return image;
}
static plutovg_surface_t* decode_picture(const unsigned char* data, int n, int thumb) {
    if (n>3 && data[0]==0xff && data[1]==0xd8) return read_jpeg(data,n,thumb);
    // Some supplied .jpg files are WebP containers. Trust their signature.
    if (n < 12 || memcmp(data,"RIFF",4) || memcmp(data+8,"WEBP",4))
        return plutovg_surface_load_from_image_data(data, n);
    WebPDecoderConfig cfg;
    if (!WebPInitDecoderConfig(&cfg) || WebPGetFeatures(data,n,&cfg.input)!=VP8_STATUS_OK) return NULL;
    int w=cfg.input.width, h=cfg.input.height;
    if (w<=0 || h<=0 || (uint64_t)w*h > 16*1024*1024) return NULL;
    plutovg_surface_t* image=plutovg_surface_create(w,h);
    if (!image) return NULL;
    cfg.output.colorspace=MODE_bgrA; // premultiplied ARGB on x86
    cfg.output.is_external_memory=1;
    cfg.output.u.RGBA.rgba=plutovg_surface_get_data(image);
    cfg.output.u.RGBA.stride=plutovg_surface_get_stride(image);
    cfg.output.u.RGBA.size=(size_t)h*cfg.output.u.RGBA.stride;
    VP8StatusCode status=WebPDecode(data,n,&cfg);
    WebPFreeDecBuffer(&cfg.output);
    if (status!=VP8_STATUS_OK) { plutovg_surface_destroy(image); return NULL; }
    return image;
}
plutovg_surface_t* wall_image_decode(const char* path,int thumb) {
    int n;
    unsigned char* data = wall_read(path, &n);
    if (!data) return NULL;
    plutovg_surface_t* pic = decode_picture(data, n, thumb);
    free(data);
    return pic;
}
plutovg_surface_t* wall_image_load(const char* path) { return wall_image_decode(path,0); }
static void wall_compose(plutovg_surface_t* pic);
int wall_select(const char* path, plutovg_surface_t* preview) {
    if (!preview) return 0;
    int n;
    unsigned char* data = wall_read(path, &n);
    if (!data) return 0;
    const char* dest = wall_store_path();
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s.tmp", dest);
    FILE* f = fopen(tmp, "wb");
    int ok = 0;
    if (f) {
        ok = fwrite(data, 1, (size_t)n, f) == (size_t)n;
        if (fclose(f)) ok = 0;
        if (ok && rename(tmp, dest)) ok = 0;
        if (!ok) remove(tmp);
    }
    free(data);
    if (!ok) return 0;
    P.wall = 0;
    P.gallery = 0;
    P.wall_fit = 0;
    wall_compose(plutovg_surface_reference(preview));
    return 1;
}

void wall_build(void) {
    const char* path = gallery_path(P.gallery - 1);
    plutovg_surface_t* pic = P.wall == 0 ? wall_image_load(path ? path : wall_store_path()) : NULL;
    if (!pic && P.wall == 0 && wall_jpg_len) pic = plutovg_surface_load_from_image_data(wall_jpg, (int)wall_jpg_len);
    if (!pic && P.wall == 0) pic = wall_image_load("/WALLS/NATIVE.JPG");
    wall_compose(pic);
}

void wall_apply(plutovg_surface_t* pic) {
    wall_compose(plutovg_surface_reference(pic));
}

// The regular vector texture path picks one texel. For photos preserve
// native pixels, average the covered source area on reduction, and use
// four-tap Catmull-Rom interpolation for enlargement. Only runs on change.
typedef struct { int start, count; float weight[4]; } sample_span_t;
static sample_span_t sample_span(float pos, float step) {
    sample_span_t s;
    if (step >= 1) {
        s.start = (int)floorf(pos);
        s.count = (int)ceilf(pos+step) - s.start;
        s.weight[0] = (1 - (pos-s.start)) / step;
        s.weight[1] = 1 / step;
        s.weight[2] = (pos+step - (s.start+s.count-1)) / step;
        if (s.count==1) s.weight[0]=1;
    } else {
        float center=pos+(step-1)*.5f, t=center-floorf(center);
        s.start=(int)floorf(center)-1;
        s.count=4;
        s.weight[0]=-.5f*t*(1-t)*(1-t);
        s.weight[1]=1+t*t*(1.5f*t-2.5f);
        s.weight[2]=.5f*t*(1+t*(4-3*t));
        s.weight[3]=-.5f*t*t*(1-t);
    }
    return s;
}
static inline int component(float value) {
    return value<0 ? 0 : value>255 ? 255 : (int)(value+.5f);
}
static inline uint32_t filter_line(const uint32_t* p, int length, int stride,
                                   const sample_span_t* s, int reduce) {
    float red=0,green=0,blue=0;
    for (int i=0; i<s->count; i++) {
        int index=s->start+i;
        if (index<0) index=0;
        if (index>=length) index=length-1;
        float a=s->weight[reduce ? (i==0 ? 0 : i==s->count-1 ? 2 : 1) : i];
        uint32_t c=p[(size_t)index*stride];
        red+=a*((c>>16)&255); green+=a*((c>>8)&255); blue+=a*(c&255);
    }
    return RGB(component(red),component(green),component(blue));
}
void wall_resample(plutovg_surface_t* dst, rect_t r, plutovg_surface_t* src, float anchor) {
    if (r.w<=0 || r.h<=0) return;
    int w=plutovg_surface_get_width(src), h=plutovg_surface_get_height(src);
    int ss=plutovg_surface_get_stride(src)/4, ds=plutovg_surface_get_stride(dst)/4;
    const uint32_t* in=(const uint32_t*)plutovg_surface_get_data(src);
    uint32_t* out=(uint32_t*)plutovg_surface_get_data(dst)+(size_t)r.y*ds+r.x;
    float step=fminf((float)w/r.w,(float)h/r.h);
    float left=(w-r.w*step)*.5f, top=(h-r.h*step)*anchor;
    if (step==1) {
        in+=(size_t)lroundf(top)*ss+lroundf(left);
        for (int y=0;y<r.h;y++) memcpy(out+(size_t)y*ds,in+(size_t)y*ss,r.w*4);
        return;
    }
    sample_span_t* horizontal=malloc(sizeof(*horizontal)*r.w);
    // Cache horizontal rows in a ring. Even large portrait files never
    // require a second full-size source bitmap.
    int rows=step<1 ? 4 : (int)ceilf(step)+2;
    uint32_t* temp=malloc((size_t)r.w*rows*2*sizeof(uint32_t));
    if (!horizontal || !temp) {
        free(horizontal); free(temp);
        plutovg_canvas_t* c=plutovg_canvas_create(dst);
        plutovg_matrix_t m;
        plutovg_matrix_init_translate(&m,r.x-left/step,r.y-top/step);
        plutovg_matrix_scale(&m,1/step,1/step);
        plutovg_canvas_set_texture(c,src,PLUTOVG_TEXTURE_TYPE_PLAIN,1,&m);
        plutovg_canvas_fill_rect(c,r.x,r.y,r.w,r.h);
        plutovg_canvas_destroy(c);
        return;
    }
    for (int x=0;x<r.w;x++) horizontal[x]=sample_span(left+x*step,step);
    int next=-1;
    for (int y=0;y<r.h;y++) {
        sample_span_t vertical=sample_span(top+y*step,step);
        if (next<vertical.start) next=vertical.start;
        while (next<vertical.start+vertical.count) {
            int sy=next<0 ? 0 : next>=h ? h-1 : next;
            const uint32_t* row=in+(size_t)sy*ss;
            uint32_t* line=temp+((next+rows)%rows)*r.w;
            for (int x=0;x<r.w;x++) line[x]=filter_line(row,w,1,&horizontal[x],step>=1);
            memcpy(line+(size_t)rows*r.w,line,(size_t)r.w*4);
            next++;
        }
        const uint32_t* first=temp+((vertical.start+rows)%rows)*r.w;
        vertical.start=0;
        for (int x=0;x<r.w;x++) out[x]=filter_line(first+x,rows,r.w,&vertical,step>=1);
        out+=ds;
    }
    free(temp); free(horizontal);
}

static void wall_compose(plutovg_surface_t* pic) {
    if (!wall) wall = plutovg_surface_create(SW, SH);
    if (wall_scene) plutovg_surface_destroy(wall_scene);
    wall_scene = plutovg_surface_reference(wall);
    if (pic) {
        int pw = plutovg_surface_get_width(pic), ph = plutovg_surface_get_height(pic);
        wall_resample(wall, R(0,0,SW,SH), pic, lock_crop(pic));
        if (P.wall_fit) {
            // The lock mask, glass and parallax must use one undistorted image.
            // Keep that frame before adding desktop-only side panels.
            plutovg_surface_t* full = plutovg_surface_create(SW, SH);
            if (full) {
                memcpy(plutovg_surface_get_data(full), plutovg_surface_get_data(wall), (size_t)SW*SH*4);
                plutovg_surface_destroy(wall_scene);
                wall_scene = full;
            }
            plutovg_surface_t* bg = blurred(wall, 64, 0.8f);
            memcpy(plutovg_surface_get_data(wall), plutovg_surface_get_data(bg), (size_t)SW*SH*4);
            plutovg_surface_destroy(bg);
            float k = fminf((float)SW/pw,(float)SH/ph);
            int w=(int)lroundf(pw*k), h=(int)lroundf(ph*k);
            wall_resample(wall, R((SW-w)/2,(SH-h)/2,w,h),pic,.5f);
        }
        plutovg_surface_destroy(pic);
    } else {
        wall_gradient(wall);
    }
    lock_wall_build();
    scrim(wall);
    if (wall_scene != wall) scrim(wall_scene);
    if (wall_glass) plutovg_surface_destroy(wall_glass);
    if (wall_lock) plutovg_surface_destroy(wall_lock);
    float blur = P.tone == 0 ? 34 : P.tone == 1 ? 26 : 8, sat = P.tone == 0 ? 1.3f : P.tone == 1 ? 2.0f : 1.1f;
    wall_glass = blurred(wall, blur, sat);
    wall_lock = blurred(wall_scene, 18, 1.0f);
    wall_ver++;
}

// A shadow for a box on its way somewhere (a window opening): the shadow of
// the box's final size, stretched to where it is now, at alpha k
void shadow_fit(float fx, float fy, float fw, float fh, int w0, int h0, float r, float dy, float blur, float spread, col_t c, float k) {
    if (fw < 4 || fh < 4 || k <= 0.01f) return;
    shad_t* s = shadow_mask(w0, h0, (int)r, (int)blur, (int)spread);
    float sx = fw / w0, sy = fh / h0;
    float ox = fx - s->ext * sx, oy = fy + dy * sy - s->ext * sy;
    rect_t all = rect_and(R((int)ox, (int)oy, (int)((w0 + 2 * s->ext) * sx) + 1, (int)((h0 + 2 * s->ext) * sy) + 1), clip);
    if (rect_empty(all)) return;
    uint32_t ca = (uint32_t)((c >> 24) * k), cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
    rect_t in = R((int)fx + 6, (int)fy + 6, (int)fw - 12, (int)fh - 12);
    for (int yy = all.y; yy < all.y + all.h; yy++) {
        float my = (yy - oy) / sy / 4.0f - 0.5f;
        int my0 = (int)floorf(my);
        float fyy = my - my0;
        if (my0 < 0) { my0 = 0; fyy = 0; }
        if (my0 >= s->mh - 1) { my0 = s->mh - 2; fyy = 1; }
        const uint8_t* r0 = s->m + (size_t)my0 * s->mw;
        const uint8_t* r1 = r0 + s->mw;
        uint32_t* p = fb + (size_t)yy * SW;
        int iny = yy >= in.y && yy < in.y + in.h;
        for (int xx = all.x; xx < all.x + all.w; xx++) {
            if (iny && xx >= in.x && xx < in.x + in.w) { xx = in.x + in.w - 1; continue; }
            float mx = (xx - ox) / sx / 4.0f - 0.5f;
            int mx0 = (int)floorf(mx);
            float fxx = mx - mx0;
            if (mx0 < 0) { mx0 = 0; fxx = 0; }
            if (mx0 >= s->mw - 1) { mx0 = s->mw - 2; fxx = 1; }
            float v = (r0[mx0] * (1 - fxx) + r0[mx0 + 1] * fxx) * (1 - fyy) + (r1[mx0] * (1 - fxx) + r1[mx0 + 1] * fxx) * fyy;
            uint32_t a = (uint32_t)(v * ca / 255.0f + 0.5f);
            if (a) p[xx] = over(p[xx], cr, cg, cb, a);
        }
    }
}

// A copy of a box of the frame, its corners rounded off (alpha), for moving
// it about: a window that opens, closes or goes to the dock
plutovg_surface_t* snap_rect(rect_t r, float radius) {
    plutovg_surface_t* s = plutovg_surface_create(r.w, r.h);
    uint32_t* d = (uint32_t*)plutovg_surface_get_data(s);
    int st = plutovg_surface_get_stride(s) / 4;
    rect_t keep = rc;
    float kr = rc_r;
    int kon = rc_on;
    round_clip(r, radius);
    for (int y = 0; y < r.h; y++)
        for (int x = 0; x < r.w; x++) {
            int X = r.x + x, Y = r.y + y;
            uint32_t p = X >= 0 && Y >= 0 && X < SW && Y < SH ? fb[(size_t)Y * SW + X] : 0xFF000000u;
            int k = rc_cover(X, Y);
            if (k >= 256) { d[(size_t)y * st + x] = p; continue; }
            uint32_t a = (uint32_t)k * 255 >> 8;
            d[(size_t)y * st + x] = (a << 24) | ((((p >> 16) & 255) * a / 255) << 16) | ((((p >> 8) & 255) * a / 255) << 8) | ((p & 255) * a / 255);
        }
    rc = keep; rc_r = kr; rc_on = kon;
    return s;
}

// a picture (premultiplied) put in a box, faded by k
void draw_fit(plutovg_surface_t* s, float x, float y, float w, float h, float k) {
    int sw = plutovg_surface_get_width(s), sh = plutovg_surface_get_height(s);
    plutovg_matrix_t m;
    plutovg_matrix_init_translate(&m, x, y);
    plutovg_matrix_scale(&m, w / sw, h / sh);
    plutovg_canvas_set_texture(cv, s, PLUTOVG_TEXTURE_TYPE_PLAIN, k, &m);
    plutovg_canvas_new_path(cv);
    plutovg_canvas_rect(cv, x, y, w, h);
    plutovg_canvas_fill(cv);
}

// Fading something in: keep what is under it, draw it, then mix the two
uint32_t* keep_rect(rect_t r) {
    r = rect_and(r, clip);
    if (rect_empty(r)) return NULL;
    uint32_t* k = malloc((size_t)r.w * r.h * 4);
    if (!k) return NULL;
    for (int y = 0; y < r.h; y++) memcpy(k + (size_t)y * r.w, fb + (size_t)(r.y + y) * SW + r.x, (size_t)r.w * 4);
    return k;
}
void fade_from(uint32_t* kept, rect_t r, float t) {
    r = rect_and(r, clip);
    if (!kept || rect_empty(r)) { free(kept); return; }
    uint32_t a = (uint32_t)(t < 0 ? 0 : t > 1 ? 256 : t * 256), ia = 256 - a;
    for (int y = 0; y < r.h; y++) {
        uint32_t* d = fb + (size_t)(r.y + y) * SW + r.x;
        const uint32_t* s = kept + (size_t)y * r.w;
        for (int x = 0; x < r.w; x++) {
            uint32_t p = d[x], q = s[x];
            if (p == q) continue;
            d[x] = 0xFF000000u | (((((p >> 16) & 255) * a + ((q >> 16) & 255) * ia) >> 8) << 16)
                 | (((((p >> 8) & 255) * a + ((q >> 8) & 255) * ia) >> 8) << 8) | (((p & 255) * a + (q & 255) * ia) >> 8);
        }
    }
    free(kept);
}

// --- Liquid glass (stage 78) ---------------------------------------------------------------
// A pane of thick clear glass over what is already drawn: what is behind shows
// through lightly blurred, the edge bends it like a lens (red and blue bend a
// little differently there), a thin rim catches the light from the top left and
// a fainter one the bottom. The glass is dimmed just enough that its text stays
// readable: dark glass with white text over most pictures, light glass with dark
// text over bright ones (Apple's guidance for its clear glass: a dark layer of
// about 35 % over bright backgrounds). *mode keeps the choice between frames
// (it changes only well past the middle, so it does not flicker).
static uint8_t* lg_src;      // what was behind, as it was read
static uint8_t* lg_blur;     // and blurred
static size_t lg_cap;
static rect_t lg_at;
static int lg_rad;

static void lg_box(uint8_t* m, int w, int h, int stride, int r) {
    if (r < 1) return;
    uint8_t* t = malloc((size_t)(w > h ? w : h));
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < h; y++) {
            uint8_t* row = m + (size_t)y * w * 3;
            for (int c = 0; c < 3; c++) {
                int s = 0;
                for (int i = -r; i <= r; i++) s += row[(i < 0 ? 0 : i >= w ? w - 1 : i) * 3 + c];
                for (int x = 0; x < w; x++) {
                    t[x] = (uint8_t)(s / (2 * r + 1));
                    int a = x - r, b = x + r + 1;
                    s += row[(b >= w ? w - 1 : b) * 3 + c] - row[(a < 0 ? 0 : a) * 3 + c];
                }
                for (int x = 0; x < w; x++) row[x * 3 + c] = t[x];
            }
        }
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 3; c++) {
                int s = 0;
                for (int i = -r; i <= r; i++) s += m[((size_t)(i < 0 ? 0 : i >= h ? h - 1 : i) * w + x) * 3 + c];
                for (int y = 0; y < h; y++) {
                    t[y] = (uint8_t)(s / (2 * r + 1));
                    int a = y - r, b = y + r + 1;
                    s += m[((size_t)(b >= h ? h - 1 : b) * w + x) * 3 + c] - m[((size_t)(a < 0 ? 0 : a) * w + x) * 3 + c];
                }
                for (int y = 0; y < h; y++) m[((size_t)y * w + x) * 3 + c] = t[y];
            }
    }
    (void)stride;
    free(t);
}

static inline float lg_lin(float v) { v /= 255.f; return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f); }
static inline float lg_clamp(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

int liquid_glass(float x, float y, float w, float h, float r, float alpha, int* mode) {
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    rect_t B = rect_and(R((int)floorf(x), (int)floorf(y), (int)ceilf(x + w) - (int)floorf(x), (int)ceilf(y + h) - (int)floorf(y)), clip);
    int light = mode ? *mode : 0;
    if (rect_empty(B) || alpha <= 0.01f) return light;
    float thick = fminf(fminf(w, h) * 0.5f, 18.f);      // how far in from the edge the glass bends
    float bend = fminf(thick * 0.9f, 14.f);             // at most this many pixels
    int rad = h < 40 ? 3 : 5;                          // a light blur: the glass is clear
    int M = (int)bend + rad * 3 + 2;
    rect_t S = rect_and(R(B.x - M, B.y - M, B.w + 2 * M, B.h + 2 * M), rect_and(clip, R(0, 0, SW, SH)));
    size_t n = (size_t)S.w * S.h * 3;
    if (n > lg_cap) { free(lg_src); free(lg_blur); lg_src = malloc(n); lg_blur = malloc(n); lg_cap = n; lg_at = R(0, 0, 0, 0); }
    // read what is behind; blur it again only when it changed
    int same = lg_at.x == S.x && lg_at.y == S.y && lg_at.w == S.w && lg_at.h == S.h && lg_rad == rad;
    uint8_t* o = lg_src;
    for (int yy = S.y; yy < S.y + S.h; yy++) {
        const uint32_t* row = fb + (size_t)yy * SW + S.x;
        for (int xx = 0; xx < S.w; xx++) {
            uint32_t p = row[xx];
            uint8_t rr = (uint8_t)(p >> 16), gg = (uint8_t)(p >> 8), bb = (uint8_t)p;
            if (same && (o[0] != rr || o[1] != gg || o[2] != bb)) same = 0;
            o[0] = rr; o[1] = gg; o[2] = bb; o += 3;
        }
    }
    if (!same) {
        memcpy(lg_blur, lg_src, n);
        lg_box(lg_blur, S.w, S.h, S.w, rad);
        lg_at = S; lg_rad = rad;
    }
    // how bright it is behind: a high share of the pixels (text must hold over the bright parts)
    int hist[32] = { 0 }, cnt = 0;
    for (int yy = B.y; yy < B.y + B.h; yy += 3)
        for (int xx = B.x; xx < B.x + B.w; xx += 3) {
            const uint8_t* q = lg_blur + ((size_t)(yy - S.y) * S.w + (xx - S.x)) * 3;
            float Y = 0.2126f * lg_lin(q[0]) + 0.7152f * lg_lin(q[1]) + 0.0722f * lg_lin(q[2]);
            hist[(int)(Y * 31.99f)]++; cnt++;
        }
    float Y85 = 0;
    for (int i = 0, acc = 0; i < 32; i++) { acc += hist[i]; if (acc >= cnt * 85 / 100) { Y85 = (i + 0.5f) / 32.f; break; } }
    if (light ? Y85 < 0.34f : Y85 > 0.52f) light = !light;
    if (mode) *mode = light;
    // the dimming: white text wants the glass at or under 12 % luminance, dark text at or over 40 %
    float tint = light ? lg_clamp((0.40f - Y85) / (1 - Y85 + 1e-3f), 0.16f, 0.75f)
                       : lg_clamp(1 - 0.18f / (Y85 + 1e-3f), 0.14f, 0.62f);
    float tc = light ? 255.f : 0.f;
    float cx = x + w / 2, cy = y + h / 2, hx = w / 2 - r, hy = h / 2 - r;
    for (int yy = B.y; yy < B.y + B.h; yy++) {
        uint32_t* d = fb + (size_t)yy * SW;
        float py = yy + 0.5f - cy;
        for (int xx = B.x; xx < B.x + B.w; xx++) {
            float px = xx + 0.5f - cx;
            float qx = fabsf(px) - hx, qy = fabsf(py) - hy;
            float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
            float out = sqrtf(ox * ox + oy * oy);
            float dist = out + fminf(fmaxf(qx, qy), 0) - r;          // < 0 inside
            float cov = lg_clamp(0.5f - dist, 0, 1) * alpha;
            if (cov <= 0) continue;
            // the edge's outward direction
            float nx, ny;
            if (out > 1e-4f) { nx = ox / out; ny = oy / out; }
            else if (qx > qy) { nx = 1; ny = 0; } else { nx = 0; ny = 1; }
            if (px < 0) nx = -nx;
            if (py < 0) ny = -ny;
            float u = -dist;                                          // how deep inside
            float e = u < thick ? 1 - u / thick : 0;                  // 1 at the edge
            float disp = bend * e * e;
            float col[3];
            for (int c = 0; c < 3; c++) {
                float k = c == 0 ? 1.10f : c == 2 ? 0.90f : 1.f;      // a faint colour fringe
                int sx = (int)lg_clamp(xx - nx * disp * k, (float)S.x, (float)(S.x + S.w - 1));
                int sy = (int)lg_clamp(yy - ny * disp * k, (float)S.y, (float)(S.y + S.h - 1));
                col[c] = lg_blur[((size_t)(sy - S.y) * S.w + (sx - S.x)) * 3 + c];
            }
            float L = 0.2126f * col[0] + 0.7152f * col[1] + 0.0722f * col[2];
            for (int c = 0; c < 3; c++) {
                float v = L + (col[c] - L) * 1.25f;                    // a little more colour, as glass shows it
                col[c] = v + (tc - v) * tint;
            }
            // the rim: bright where the edge faces the light (top left), faint at the bottom
            float face = -(nx * 0.55f + ny * 0.83f);
            float thin = lg_clamp(1.6f - u, 0, 1);
            float soft = e * e;
            float add = thin * (face > 0 ? 0.22f + 0.50f * face : 0.10f + 0.18f * -face) + soft * 0.10f * (face > 0 ? face : 0);
            // a soft sheen over the top, as light lies on curved glass
            float top = (yy + 0.5f - y) / (h < 60 ? h : 60);
            if (top < 1) add += 0.07f * (1 - top) * (1 - top);
            float sub = soft * 0.10f * (face < 0 ? -face : 0) * (light ? 0.6f : 1.f);
            uint32_t p = d[xx];
            float bg[3] = { (float)((p >> 16) & 255), (float)((p >> 8) & 255), (float)(p & 255) };
            uint32_t res = 0xFF000000u;
            for (int c = 0; c < 3; c++) {
                float v = col[c] + (255 - col[c]) * add - col[c] * sub;
                v = bg[c] + (v - bg[c]) * cov;
                res |= (uint32_t)lg_clamp(v + 0.5f, 0, 255) << (16 - 8 * c);
            }
            d[xx] = res;
        }
    }
    return light;
}

// text on the glass: 0 main, 1 quieter, 2 faint lines and button fills
col_t glass_ink(int light, int which) {
    if (light) return which == 0 ? HEX(0x141418) : which == 1 ? HEX(0x3c3c44) : RGBA(0, 0, 0, 40);
    return which == 0 ? HEX(0xFFFFFF) : which == 1 ? RGBA(255, 255, 255, 190) : RGBA(255, 255, 255, 38);
}
// a colour that still reads on light glass
col_t glass_accent(int light, col_t c) { return light ? mix(c, HEX(0x000000), 0.38f) : c; }

// the lowest row in r where the frame differs from a copy keep_rect made
// of it, or -1 (stage 80: Settings draws its page once to see how tall it is)
int changed_bottom(const uint32_t* kept, rect_t r) {
    r = rect_and(r, clip);
    if (!kept || rect_empty(r)) return -1;
    for (int y = r.h - 1; y >= 0; y--) {
        const uint32_t* d = fb + (size_t)(r.y + y) * SW + r.x;
        const uint32_t* k = kept + (size_t)y * r.w;
        if (memcmp(d, k, (size_t)r.w * 4)) return r.y + y;
    }
    return -1;
}
