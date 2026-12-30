// text.c - text in Inter and JetBrains Mono (SIL Open Font License 1.1),
// drawn with stb_truetype (public domain / MIT, Sean Barrett). Each glyph is
// drawn once per size and quarter-pixel position and kept.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "desk.h"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma clang diagnostic ignored "-Wunused-function"
#include "stb_truetype.h"

extern const unsigned char font_reg[], font_med[], font_semi[], font_bold[], font_disp[], font_mono[], font_clock[];
static stbtt_fontinfo fi[F_COUNT];
static float asc[F_COUNT], desc_[F_COUNT];   // in em

typedef struct {
    uint64_t key;
    int w, h, ox, oy;
    float adv;
    uint8_t* bm;
} glyph_t;
#define GCACHE 8192
static glyph_t* gc;
static uint8_t gamma_lut[256];

void text_init(void) {
    const unsigned char* d[F_COUNT] = { font_reg, font_med, font_semi, font_bold, font_disp, font_mono, font_clock };
    for (int i = 0; i < F_COUNT; i++) {
        stbtt_InitFont(&fi[i], d[i], stbtt_GetFontOffsetForIndex(d[i], 0));
        int a, ds, g;
        stbtt_GetFontVMetrics(&fi[i], &a, &ds, &g);
        float em = stbtt_ScaleForMappingEmToPixels(&fi[i], 1.0f);
        asc[i] = a * em;
        desc_[i] = -ds * em;
    }
    gc = calloc(GCACHE, sizeof *gc);
    for (int i = 0; i < 256; i++) gamma_lut[i] = (uint8_t)(powf(i / 255.f, 1 / 1.2f) * 255 + 0.5f);
}

static uint32_t utf8(const char** s) {
    const unsigned char* p = (const unsigned char*)*s;
    uint32_t c = *p++;
    if (c >= 0xF0 && p[0] && p[1] && p[2]) { c = ((c & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
    else if (c >= 0xE0 && p[0] && p[1]) { c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
    else if (c >= 0xC0 && p[0]) { c = ((c & 31) << 6) | (p[0] & 63); p += 1; }
    *s = (const char*)p;
    return c;
}

static glyph_t* glyph(int f, float size, uint32_t cp, int sub) {
    int sz = (int)(size * 4 + 0.5f);
    uint64_t key = ((uint64_t)f << 56) | ((uint64_t)sz << 40) | ((uint64_t)sub << 32) | cp;
    uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 51) & (GCACHE - 1);
    for (int probe = 0; probe < 8; probe++) {
        glyph_t* g = &gc[(h + probe) & (GCACHE - 1)];
        if (g->key == key + 1) return g;
        if (!g->key || probe == 7) {
            if (g->key) free(g->bm);
            float sc = stbtt_ScaleForMappingEmToPixels(&fi[f], size);
            int gi = stbtt_FindGlyphIndex(&fi[f], (int)cp);
            if (!gi && cp > 127) gi = stbtt_FindGlyphIndex(&fi[F_MONO], (int)cp) ? 0 : 0;
            int adv, lsb;
            stbtt_GetGlyphHMetrics(&fi[f], gi, &adv, &lsb);
            g->adv = adv * sc;
            int x0, y0, x1, y1;
            stbtt_GetGlyphBitmapBoxSubpixel(&fi[f], gi, sc, sc, sub / 4.0f, 0, &x0, &y0, &x1, &y1);
            g->w = x1 - x0; g->h = y1 - y0; g->ox = x0; g->oy = y0;
            g->bm = NULL;
            if (g->w > 0 && g->h > 0) {
                g->bm = malloc((size_t)g->w * g->h);
                stbtt_MakeGlyphBitmapSubpixel(&fi[f], g->bm, g->w, g->h, g->w, sc, sc, sub / 4.0f, 0, gi);
                for (int i = 0; i < g->w * g->h; i++) g->bm[i] = gamma_lut[g->bm[i]];
            }
            g->key = key + 1;
            return g;
        }
    }
    return NULL;
}

static void draw_glyph(glyph_t* g, int x, int y, col_t c) {
    if (!g->bm) return;
    rect_t r = rect_and(R(x, y, g->w, g->h), clip);
    if (rect_empty(r)) return;
    uint32_t ca = c >> 24, cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
    for (int yy = r.y; yy < r.y + r.h; yy++) {
        const uint8_t* s = g->bm + (size_t)(yy - y) * g->w + (r.x - x);
        uint32_t* p = fb + (size_t)yy * SW + r.x;
        for (int xx = 0; xx < r.w; xx++) {
            uint32_t a = s[xx] * ca / 255;
            if (!a) continue;
            uint32_t d = p[xx], ia = 255 - a;
            p[xx] = 0xFF000000u | (((cr * a + ((d >> 16) & 255) * ia) / 255) << 16)
                  | (((cg * a + ((d >> 8) & 255) * ia) / 255) << 8) | ((cb * a + (d & 255) * ia) / 255);
        }
    }
}

// One pass for drawing and measuring. tnum: digits as wide as "0"
static float run(int f, float size, float x, float y, col_t c, const char* s, float ls, int draw, int tnum) {
    if (!s) return 0;
    float sc = stbtt_ScaleForMappingEmToPixels(&fi[f], size);
    float base = y + asc[f] * size;
    float pen = x;
    int prev = 0;
    float zero = tnum ? glyph(f, size, '0', 0)->adv : 0;
    while (*s) {
        uint32_t cp = utf8(&s);
        int gi = stbtt_FindGlyphIndex(&fi[f], (int)cp);
        if (prev && gi) pen += stbtt_GetGlyphKernAdvance(&fi[f], prev, gi) * sc;
        int sub = (int)((pen - floorf(pen)) * 4) & 3;
        glyph_t* g = glyph(f, size, cp, sub);
        if (!g) break;
        float adv = g->adv, off = 0;
        if (tnum && cp >= '0' && cp <= '9') { off = (zero - adv) / 2; adv = zero; }
        if (draw) draw_glyph(g, (int)floorf(pen + off) + g->ox, (int)floorf(base + 0.5f) + g->oy, c);
        pen += adv + ls;
        prev = gi;
    }
    return pen - x - (pen > x ? ls : 0);
}

float text(int f, float size, float x, float y, col_t c, const char* s) { return run(f, size, x, y, c, s, 0, 1, 0); }
float text_ls(int f, float size, float x, float y, col_t c, const char* s, float ls) { return run(f, size, x, y, c, s, ls, 1, 0); }
float text_w(int f, float size, const char* s) { return run(f, size, 0, 0, 0, s, 0, 0, 0); }
float text_w_ls(int f, float size, const char* s, float ls) { return run(f, size, 0, 0, 0, s, ls, 0, 0); }
float text_c(int f, float size, float cx, float y, col_t c, const char* s) { float w = text_w(f, size, s); text(f, size, cx - w / 2, y, c, s); return w; }
float text_r(int f, float size, float rx, float y, col_t c, const char* s) { float w = text_w(f, size, s); text(f, size, rx - w, y, c, s); return w; }
float text_tnum(int f, float size, float x, float y, col_t c, const char* s, float ls) { return run(f, size, x, y, c, s, ls, 1, 1); }
float text_tnum_w(int f, float size, const char* s, float ls) { return run(f, size, 0, 0, 0, s, ls, 0, 1); }
float font_line(int f, float size) { return (asc[f] + desc_[f]) * size; }

// The longest start of s that fits, with "…" when cut
int text_fit(int f, float size, const char* s, float maxw, char* out, int cap) {
    int n = (int)strlen(s);
    if (n >= cap) n = cap - 1;
    memcpy(out, s, (size_t)n);
    out[n] = 0;
    if (text_w(f, size, out) <= maxw) return n;
    while (n > 0) {
        n--;
        while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80) n--;
        memcpy(out + n, "\xE2\x80\xA6", 4);
        if (text_w(f, size, out) <= maxw) return n;
    }
    return 0;
}

// Words to lines of at most maxw
int text_wrap(int f, float size, const char* s, float maxw, char lines[][128], int maxl) {
    int nl = 0;
    char cur[128] = "";
    while (*s && nl < maxl) {
        const char* e = s;
        while (*e && *e != ' ' && *e != '\n') e++;
        char wbuf[128];
        int wl = (int)(e - s) < 127 ? (int)(e - s) : 127;
        memcpy(wbuf, s, (size_t)wl);
        wbuf[wl] = 0;
        char test[256];
        snprintf(test, sizeof test, "%s%s%s", cur, cur[0] ? " " : "", wbuf);
        if (cur[0] && text_w(f, size, test) > maxw) {
            strcpy(lines[nl++], cur);
            snprintf(cur, sizeof cur, "%s", wbuf);
        } else {
            snprintf(cur, sizeof cur, "%s", test);
        }
        if (*e == '\n') { if (nl < maxl) strcpy(lines[nl++], cur); cur[0] = 0; }
        s = *e ? e + 1 : e;
    }
    if (cur[0] && nl < maxl) strcpy(lines[nl++], cur);
    return nl;
}

// The lock screen's clock: big, stretched, drawn once a minute into a mask
static float mask_run(int f, float size, float sy, const char* s, uint8_t* m, int w, int h, float x, float y) {
    float sc = stbtt_ScaleForMappingEmToPixels(&fi[f], size), scy = sc * sy;
    float base = y + asc[f] * size * sy, pen = x;
    int prev = 0, z = stbtt_FindGlyphIndex(&fi[f], '0'), zadv, zl;
    stbtt_GetGlyphHMetrics(&fi[f], z, &zadv, &zl);
    while (*s) {
        uint32_t cp = utf8(&s);
        int gi = stbtt_FindGlyphIndex(&fi[f], (int)cp);
        if (prev && gi) pen += stbtt_GetGlyphKernAdvance(&fi[f], prev, gi) * sc;
        int adv, lsb;
        stbtt_GetGlyphHMetrics(&fi[f], gi, &adv, &lsb);
        float a = adv * sc, off = 0;
        if (cp >= '0' && cp <= '9') { off = (zadv * sc - a) / 2; a = zadv * sc; }
        if (m) {
            int x0, y0, x1, y1;
            float px = pen + off;
            stbtt_GetGlyphBitmapBoxSubpixel(&fi[f], gi, sc, scy, px - floorf(px), 0, &x0, &y0, &x1, &y1);
            int gw = x1 - x0, gh = y1 - y0;
            if (gw > 0 && gh > 0) {
                uint8_t* g = malloc((size_t)gw * gh);
                stbtt_MakeGlyphBitmapSubpixel(&fi[f], g, gw, gh, gw, sc, scy, px - floorf(px), 0, gi);
                int ox = (int)floorf(px) + x0, oy = (int)floorf(base + 0.5f) + y0;
                for (int yy = 0; yy < gh; yy++) {
                    int ty = oy + yy;
                    if (ty < 0 || ty >= h) continue;
                    for (int xx = 0; xx < gw; xx++) {
                        int tx = ox + xx;
                        if (tx < 0 || tx >= w) continue;
                        int v = m[(size_t)ty * w + tx] + g[(size_t)yy * gw + xx];
                        m[(size_t)ty * w + tx] = (uint8_t)(v > 255 ? 255 : v);
                    }
                }
                free(g);
            }
        }
        pen += a;
        prev = gi;
    }
    return pen - x;
}
float text_mask(int f, float size, float sy, const char* s, uint8_t* m, int w, int h, float x, float y) { return mask_run(f, size, sy, s, m, w, h, x, y); }
float text_mask_w(int f, float size, const char* s) { return mask_run(f, size, 1, s, NULL, 0, 0, 0, 0); }
