// gfx.c - the frame, clipping, shapes, glass and shadows
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "desk.h"
#include "lock.h"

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

void wall_build(void) {
    if (!wall) wall = plutovg_surface_create(SW, SH);
    plutovg_surface_t* pic = P.wall == 0 && wall_jpg_len ? plutovg_surface_load_from_image_data(wall_jpg, (int)wall_jpg_len) : NULL;
    if (pic) {
        plutovg_canvas_t* c = plutovg_canvas_create(wall);
        int pw = plutovg_surface_get_width(pic), ph = plutovg_surface_get_height(pic);
        float k = (float)SW / pw > (float)SH / ph ? (float)SW / pw : (float)SH / ph;   // object-fit: cover
        plutovg_matrix_t m;
        plutovg_matrix_init_translate(&m, (SW - pw * k) / 2, (SH - ph * k) / 2);
        plutovg_matrix_scale(&m, k, k);
        plutovg_canvas_set_texture(c, pic, PLUTOVG_TEXTURE_TYPE_PLAIN, 1, &m);
        plutovg_canvas_fill_rect(c, 0, 0, SW, SH);
        plutovg_canvas_destroy(c);
        plutovg_surface_destroy(pic);
    } else {
        wall_gradient(wall);
    }
    scrim(wall);
    if (wall_glass) plutovg_surface_destroy(wall_glass);
    if (wall_lock) plutovg_surface_destroy(wall_lock);
    float blur = P.tone == 0 ? 34 : P.tone == 1 ? 26 : 8, sat = P.tone == 0 ? 1.3f : P.tone == 1 ? 2.0f : 1.1f;
    wall_glass = blurred(wall, blur, sat);
    wall_lock = blurred(wall, 18, 1.0f);
    lock_wall_build();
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
