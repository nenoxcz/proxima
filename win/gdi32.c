// Stage 73 (Window Hop): GDI32.DLL, Windows' drawing calls, on Proxima.
//
// Device contexts draw into 32-bit pictures: a window's frame (USER32 asks
// for its DC with PxDcForFrame) or a bitmap selected into a memory DC.
// What programs and games use most is here: bitmaps and DIB sections (32,
// 24, 16 and 8 bits, top-down or bottom-up), BitBlt, StretchBlt,
// StretchDIBits, SetDIBitsToDevice, brushes, pens, lines, rectangles,
// ellipses, pixels, and text in a fixed 8 x 16 font (the console's font,
// doubled in height; larger sizes scale it). Regions are rectangles.
// OpenGL's pixel format calls answer as if one format existed.
#define PXW_GDI32
#include "pxgui.h"

#include "font8.h"

int _fltused;                      // the compiler asks for it when floating point is used (Ellipse)

enum { O_DC = 1, O_BITMAP, O_BRUSH, O_PEN, O_FONT, O_REGION, O_PALETTE };
#define MAGIC 0x47445830u          // "0XDG"

typedef struct {
    uint32_t magic, type;
    int stock;
} ghdr_t;

typedef struct {
    ghdr_t h;
    int w, h2, bpp;
    int stride;                    // bytes
    int flip;                      // bottom-up rows
    uint8_t* bits;
    int own;                       // bits are ours
    uint32_t pal[256];
    uint32_t mask[3];              // BI_BITFIELDS (16 and 32 bits)
    int selected;                  // in a DC now
} bmp_t;

typedef struct { ghdr_t h; COLORREF c; int null; } brush_t;
typedef struct { ghdr_t h; COLORREF c; int width, null; } pen_t;
typedef struct { ghdr_t h; int height, weight, scale; WCHAR face[32]; } font_t;
typedef struct { ghdr_t h; RECT r; } rgn_t;

typedef struct {
    ghdr_t h;
    int kind;                      // 0 memory, 1 a window's frame, 2 the screen (draws nothing)
    bmp_t frame;                   // kind 1: the frame, as a bitmap
    bmp_t* bm;                     // what it draws into
    bmp_t* first_bm;               // memory DC: the 1 x 1 bitmap it came with
    brush_t* brush;
    pen_t* pen;
    font_t* font;
    COLORREF text, bk, dcbrush, dcpen;
    int bkmode, rop2, align, stretch, mapmode;
    int px, py;                    // the pen's place
    int ox, oy;                    // viewport origin (device = logical + origin)
    RECT clip;                     // device coordinates; right == 0: none
    int dirty;
    RECT drect;
    int saved;
    struct { brush_t* b; pen_t* p; font_t* f; COLORREF t, bk; int bkmode, ox, oy; RECT clip; } save[4];
} dc_t;

// --- Stock objects --------------------------------------------------------------------
#define NSTOCK 20
static brush_t st_brush[6];
static pen_t st_pen[3];
static font_t st_font;
static ghdr_t st_pal;
static ghdr_t* stock_of[NSTOCK];
static bmp_t mono1;                // the 1 x 1 bitmap every memory DC starts with
static uint32_t mono1_px;
static brush_t dc_brush_obj;
static pen_t dc_pen_obj;

static void stock_init(void) {
    static int done;
    if (done) return;
    done = 1;
    COLORREF bc[5] = { RGB_(255, 255, 255), RGB_(192, 192, 192), RGB_(128, 128, 128), RGB_(64, 64, 64), 0 };
    for (int i = 0; i < 6; i++) {
        st_brush[i].h = (ghdr_t){ MAGIC, O_BRUSH, 1 };
        st_brush[i].c = i < 5 ? bc[i] : 0;
        st_brush[i].null = i == 5;
        stock_of[i] = &st_brush[i].h;
    }
    COLORREF pc[3] = { RGB_(255, 255, 255), 0, 0 };
    for (int i = 0; i < 3; i++) {
        st_pen[i].h = (ghdr_t){ MAGIC, O_PEN, 1 };
        st_pen[i].c = pc[i];
        st_pen[i].width = 1;
        st_pen[i].null = i == 2;
        stock_of[6 + i] = &st_pen[i].h;
    }
    st_font.h = (ghdr_t){ MAGIC, O_FONT, 1 };
    st_font.height = 16;
    st_font.scale = 1;
    st_font.weight = 400;
    for (int i = 10; i <= 17; i++) stock_of[i] = &st_font.h;
    st_pal = (ghdr_t){ MAGIC, O_PALETTE, 1 };
    stock_of[15] = &st_pal;
    dc_brush_obj.h = (ghdr_t){ MAGIC, O_BRUSH, 1 };
    dc_pen_obj.h = (ghdr_t){ MAGIC, O_PEN, 1 };
    dc_pen_obj.width = 1;
    stock_of[18] = &dc_brush_obj.h;
    stock_of[19] = &dc_pen_obj.h;
    mono1.h = (ghdr_t){ MAGIC, O_BITMAP, 1 };
    mono1.w = mono1.h2 = 1;
    mono1.bpp = 32;
    mono1.stride = 4;
    mono1.bits = (uint8_t*)&mono1_px;
}

static ghdr_t* obj(void* h, uint32_t type) {
    ghdr_t* o = (ghdr_t*)h;
    if (!o || (uintptr_t)o < 0x10000 || o->magic != MAGIC || (type && o->type != type)) return NULL;
    return o;
}
static dc_t* DC(HDC h) { return (dc_t*)obj(h, O_DC); }

// --- Pixels ----------------------------------------------------------------------------

static inline uint8_t* row(const bmp_t* b, int y) {
    return b->bits + (size_t)(b->flip ? b->h2 - 1 - y : y) * b->stride;
}

static inline uint32_t mask_get(uint32_t v, uint32_t m) {
    if (!m) return 0;
    int sh = __builtin_ctz(m);
    uint32_t top = m >> sh;
    uint32_t x = (v & m) >> sh;
    return top == 255 ? x : (x * 255 + top / 2) / top;
}

// one pixel of any bitmap as 0x00RRGGBB
static inline uint32_t get_px(const bmp_t* b, int x, int y) {
    const uint8_t* r = row(b, y);
    switch (b->bpp) {
    case 32:
        if (b->mask[0] && b->mask[0] != 0xFF0000) {
            uint32_t v = ((const uint32_t*)r)[x];
            return (mask_get(v, b->mask[0]) << 16) | (mask_get(v, b->mask[1]) << 8) | mask_get(v, b->mask[2]);
        }
        return ((const uint32_t*)r)[x] & 0xFFFFFF;
    case 24: { const uint8_t* p = r + x * 3; return ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0]; }
    case 16: {
        uint32_t v = ((const uint16_t*)r)[x];
        uint32_t m0 = b->mask[0] ? b->mask[0] : 0x7C00, m1 = b->mask[1] ? b->mask[1] : 0x3E0, m2 = b->mask[2] ? b->mask[2] : 0x1F;
        return (mask_get(v, m0) << 16) | (mask_get(v, m1) << 8) | mask_get(v, m2);
    }
    case 8: return b->pal[r[x]];
    case 4: return b->pal[(r[x >> 1] >> ((x & 1) ? 0 : 4)) & 15];
    case 1: return b->pal[(r[x >> 3] >> (7 - (x & 7))) & 1];
    }
    return 0;
}

static inline void put_px(bmp_t* b, int x, int y, uint32_t c) {
    if (b->bpp == 32) ((uint32_t*)row(b, y))[x] = c;
    else if (b->bpp == 24) { uint8_t* p = row(b, y) + x * 3; p[0] = (uint8_t)c; p[1] = (uint8_t)(c >> 8); p[2] = (uint8_t)(c >> 16); }
    else if (b->bpp == 16) ((uint16_t*)row(b, y))[x] = (uint16_t)(((c >> 9) & 0x7C00) | ((c >> 6) & 0x3E0) | ((c >> 3) & 0x1F));
}

static void dirty(dc_t* d, int x0, int y0, int x1, int y1) {
    if (d->kind != 1 || x1 <= x0 || y1 <= y0) return;
    if (!d->dirty) { d->drect = (RECT){ x0, y0, x1, y1 }; d->dirty = 1; return; }
    if (x0 < d->drect.left) d->drect.left = x0;
    if (y0 < d->drect.top) d->drect.top = y0;
    if (x1 > d->drect.right) d->drect.right = x1;
    if (y1 > d->drect.bottom) d->drect.bottom = y1;
}

// the drawable box in device coordinates: the bitmap, cut by the clip
static int box(dc_t* d, RECT* out) {
    if (!d || !d->bm || d->kind == 2 || (d->bm->bpp != 32 && d->bm->bpp != 24 && d->bm->bpp != 16)) return 0;
    RECT r = { 0, 0, d->bm->w, d->bm->h2 };
    if (d->clip.right > d->clip.left) {
        if (d->clip.left > r.left) r.left = d->clip.left;
        if (d->clip.top > r.top) r.top = d->clip.top;
        if (d->clip.right < r.right) r.right = d->clip.right;
        if (d->clip.bottom < r.bottom) r.bottom = d->clip.bottom;
    }
    *out = r;
    return r.right > r.left && r.bottom > r.top;
}

static uint32_t rop2_apply(int rop2, uint32_t src, uint32_t dst) {
    switch (rop2) {
    case 1: return 0;                       // R2_BLACK
    case 6: return ~dst & 0xFFFFFF;         // R2_NOT
    case 7: return src ^ dst;               // R2_XORPEN
    case 9: return ~(src ^ dst) & 0xFFFFFF; // R2_NOTXORPEN
    case 11: return dst;                    // R2_NOP
    case 15: return src | dst;              // R2_MERGEPEN
    case 16: return 0xFFFFFF;               // R2_WHITE
    default: return src;                    // R2_COPYPEN (13)
    case 12: return ~src & 0xFFFFFF;        // R2_NOTCOPYPEN
    case 14: return src & dst;              // R2_MASKPEN
    }
}

static void fill_dev(dc_t* d, int x0, int y0, int x1, int y1, uint32_t c, int rop2) {
    RECT b;
    if (!box(d, &b)) return;
    if (x0 < b.left) x0 = b.left;
    if (y0 < b.top) y0 = b.top;
    if (x1 > b.right) x1 = b.right;
    if (y1 > b.bottom) y1 = b.bottom;
    if (x1 <= x0 || y1 <= y0) return;
    bmp_t* m = d->bm;
    for (int y = y0; y < y1; y++) {
        if (m->bpp == 32 && (rop2 == 13 || !rop2)) {
            uint32_t* p = (uint32_t*)row(m, y) + x0;
            for (int x = x0; x < x1; x++) *p++ = c;
        } else {
            for (int x = x0; x < x1; x++) put_px(m, x, y, rop2_apply(rop2 ? rop2 : 13, c, get_px(m, x, y)));
        }
    }
    dirty(d, x0, y0, x1, y1);
}

static void plot(dc_t* d, const RECT* b, int x, int y, uint32_t c) {
    if (x < b->left || y < b->top || x >= b->right || y >= b->bottom) return;
    put_px(d->bm, x, y, rop2_apply(d->rop2, c, d->rop2 == 13 ? 0 : get_px(d->bm, x, y)));
    dirty(d, x, y, x + 1, y + 1);
}

// --- DCs ----------------------------------------------------------------------------------

static dc_t* dc_new(int kind) {
    stock_init();
    dc_t* d = (dc_t*)PxHeapAlloc(sizeof(dc_t), 1);
    if (!d) return NULL;
    d->h = (ghdr_t){ MAGIC, O_DC, 0 };
    d->kind = kind;
    d->brush = &st_brush[0];
    d->pen = &st_pen[1];
    d->font = &st_font;
    d->text = 0;
    d->bk = RGB_(255, 255, 255);
    d->bkmode = 2;                          // OPAQUE
    d->rop2 = 13;
    d->stretch = 1;
    d->mapmode = 1;
    d->dcbrush = RGB_(255, 255, 255);
    d->dcpen = 0;
    d->first_bm = &mono1;
    d->bm = kind == 0 ? &mono1 : NULL;
    return d;
}

EXPORT HDC PxDcForFrame(uint32_t* bits, int w, int h, int stride) {
    dc_t* d = dc_new(1);
    if (!d) return NULL;
    PxDcRetarget(d, bits, w, h, stride);
    return d;
}
EXPORT void PxDcRetarget(HDC h, uint32_t* bits, int w, int hh, int stride) {
    dc_t* d = DC(h);
    if (!d) return;
    d->frame.h = (ghdr_t){ MAGIC, O_BITMAP, 1 };
    d->frame.w = w;
    d->frame.h2 = hh;
    d->frame.bpp = 32;
    d->frame.stride = stride * 4;
    d->frame.bits = (uint8_t*)bits;
    d->bm = &d->frame;
    d->dirty = 0;
}
EXPORT int PxDcTakeDirty(HDC h, RECT* out) {
    dc_t* d = DC(h);
    if (!d || !d->dirty) return 0;
    *out = d->drect;
    d->dirty = 0;
    return 1;
}
EXPORT void PxDcReset(HDC h) {
    dc_t* d = DC(h);
    if (!d) return;
    d->brush = &st_brush[0];
    d->pen = &st_pen[1];
    d->font = &st_font;
    d->ox = d->oy = 0;
    d->clip = (RECT){ 0, 0, 0, 0 };
}

EXPORT HDC CreateCompatibleDC(HDC h) { (void)h; return dc_new(0); }
EXPORT HDC CreateDCA(const char* a, const char* b, const char* c, const void* m) { (void)a; (void)b; (void)c; (void)m; return dc_new(2); }
EXPORT HDC CreateDCW(const WCHAR* a, const WCHAR* b, const WCHAR* c, const void* m) { (void)a; (void)b; (void)c; (void)m; return dc_new(2); }
EXPORT HDC CreateICA(const char* a, const char* b, const char* c, const void* m) { return CreateDCA(a, b, c, m); }
EXPORT BOOL DeleteDC(HDC h) {
    dc_t* d = DC(h);
    if (!d) return FALSE;
    if (d->bm && d->bm != &d->frame) d->bm->selected = 0;
    d->h.magic = 0;
    PxHeapFree(d);
    return TRUE;
}

// --- Objects ------------------------------------------------------------------------------

EXPORT HGDIOBJ GetStockObject(int i) { stock_init(); return i >= 0 && i < NSTOCK ? stock_of[i] : NULL; }

static bmp_t* bmp_new(int w, int h, int bpp, int flip, void* bits) {
    if (w <= 0 || h <= 0 || w > 32768 || h > 32768) return NULL;
    bmp_t* b = (bmp_t*)PxHeapAlloc(sizeof(bmp_t), 1);
    if (!b) return NULL;
    b->h = (ghdr_t){ MAGIC, O_BITMAP, 0 };
    b->w = w; b->h2 = h; b->bpp = bpp; b->flip = flip;
    b->stride = ((w * bpp + 31) / 32) * 4;
    if (bits) b->bits = (uint8_t*)bits;
    else {
        b->bits = (uint8_t*)PxHeapAlloc((size_t)b->stride * h, 1);
        if (!b->bits) { PxHeapFree(b); return NULL; }
        b->own = 1;
    }
    for (int i = 0; i < 256; i++) b->pal[i] = (uint32_t)i * 0x010101u;
    if (bpp == 1) { b->pal[0] = 0; b->pal[1] = 0xFFFFFF; }
    return b;
}

EXPORT HBITMAP CreateCompatibleBitmap(HDC h, int w, int hh) { (void)h; return bmp_new(w ? w : 1, hh ? hh : 1, 32, 0, NULL); }
EXPORT HBITMAP CreateDiscardableBitmap(HDC h, int w, int hh) { return CreateCompatibleBitmap(h, w, hh); }
EXPORT HBITMAP CreateBitmap(int w, int h, UINT planes, UINT bpp, const void* bits) {
    (void)planes;
    int b = bpp == 1 ? 1 : 32;
    bmp_t* m = bmp_new(w, h, b, 0, NULL);
    if (m && bits) {
        // the bits of CreateBitmap rows are padded to 16 bits
        int in_stride = ((w * (int)bpp + 15) / 16) * 2;
        for (int y = 0; y < h; y++) {
            const uint8_t* s = (const uint8_t*)bits + (size_t)y * in_stride;
            if (b == 1) pxw_memcpy(row(m, y), s, (size_t)((w + 7) / 8));
            else for (int x = 0; x < w; x++) {
                uint32_t v = bpp == 32 ? ((const uint32_t*)s)[x] : bpp == 24 ? (uint32_t)(s[x*3] | s[x*3+1] << 8 | s[x*3+2] << 16) : 0;
                ((uint32_t*)row(m, y))[x] = v & 0xFFFFFF;
            }
        }
    }
    return m;
}
EXPORT HBITMAP CreateBitmapIndirect(const void* bm) {
    const struct { LONG t, w, h, wb; WORD planes, bpp; void* bits; }* b = bm;
    return b ? CreateBitmap(b->w, b->h, b->planes, b->bpp, b->bits) : NULL;
}

static void colors_from(bmp_t* b, const BITMAPINFO* bi) {
    const BITMAPINFOHEADER* h = &bi->bmiHeader;
    const uint8_t* after = (const uint8_t*)bi + h->biSize;
    if (h->biCompression == BI_BITFIELDS) {
        const uint32_t* m = (const uint32_t*)(h->biSize >= 52 ? (const uint8_t*)bi + 40 : after);
        b->mask[0] = m[0]; b->mask[1] = m[1]; b->mask[2] = m[2];
    }
    if (b->bpp <= 8) {
        int n = h->biClrUsed ? (int)h->biClrUsed : 1 << b->bpp;
        if (n > 256) n = 256;
        const RGBQUAD* q = (const RGBQUAD*)after;
        for (int i = 0; i < n; i++) b->pal[i] = ((uint32_t)q[i].rgbRed << 16) | ((uint32_t)q[i].rgbGreen << 8) | q[i].rgbBlue;
    }
}

EXPORT HBITMAP CreateDIBSection(HDC h, const BITMAPINFO* bi, UINT usage, void** bits, HANDLE sec, DWORD off) {
    (void)h; (void)usage; (void)sec; (void)off;
    if (!bi) return NULL;
    const BITMAPINFOHEADER* hd = &bi->bmiHeader;
    int bpp = hd->biBitCount;
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return NULL;
    int hh = hd->biHeight < 0 ? -hd->biHeight : hd->biHeight;
    bmp_t* b = bmp_new(hd->biWidth, hh, bpp, hd->biHeight > 0, NULL);
    if (!b) return NULL;
    colors_from(b, bi);
    if (bits) *bits = b->bits;
    return b;
}

EXPORT HBITMAP CreateDIBitmap(HDC h, const BITMAPINFOHEADER* hd, DWORD init, const void* data, const BITMAPINFO* bi, UINT usage);

EXPORT HBRUSH CreateSolidBrush(COLORREF c) {
    brush_t* b = (brush_t*)PxHeapAlloc(sizeof(brush_t), 1);
    if (!b) return NULL;
    b->h = (ghdr_t){ MAGIC, O_BRUSH, 0 };
    b->c = c & 0xFFFFFF;
    return b;
}
EXPORT HBRUSH CreateBrushIndirect(const void* lb) {
    const struct { UINT style; COLORREF c; ULONG_PTR hatch; }* l = lb;
    if (!l) return NULL;
    brush_t* b = (brush_t*)CreateSolidBrush(l->c);
    if (b && l->style == 1) b->null = 1;    // BS_NULL
    return b;
}
EXPORT HBRUSH CreateHatchBrush(int style, COLORREF c) { (void)style; return CreateSolidBrush(c); }
EXPORT HBRUSH CreatePatternBrush(HBITMAP b) { (void)b; return CreateSolidBrush(RGB_(128, 128, 128)); }
EXPORT HPEN CreatePen(int style, int width, COLORREF c) {
    pen_t* p = (pen_t*)PxHeapAlloc(sizeof(pen_t), 1);
    if (!p) return NULL;
    p->h = (ghdr_t){ MAGIC, O_PEN, 0 };
    p->c = c & 0xFFFFFF;
    p->width = width < 1 ? 1 : width;
    p->null = style == 5;                   // PS_NULL
    return p;
}
EXPORT HPEN CreatePenIndirect(const void* lp) {
    const struct { UINT style; POINT w; COLORREF c; }* l = lp;
    return l ? CreatePen((int)l->style, l->w.x, l->c) : NULL;
}
EXPORT HPEN ExtCreatePen(DWORD style, DWORD width, const void* lb, DWORD n, const DWORD* st) {
    (void)n; (void)st;
    const struct { UINT style; COLORREF c; ULONG_PTR hatch; }* l = lb;
    return CreatePen((int)(style & 15), (int)width, l ? l->c : 0);
}

static font_t* font_new(int height, int weight, const WCHAR* face) {
    font_t* f = (font_t*)PxHeapAlloc(sizeof(font_t), 1);
    if (!f) return NULL;
    f->h = (ghdr_t){ MAGIC, O_FONT, 0 };
    int hh = height < 0 ? -height : height;
    if (!hh) hh = 16;
    f->height = hh;
    f->scale = (hh + 8) / 16;
    if (f->scale < 1) f->scale = 1;
    if (f->scale > 8) f->scale = 8;
    f->weight = weight;
    for (int i = 0; face && face[i] && i < 31; i++) f->face[i] = face[i];
    return f;
}
EXPORT HFONT CreateFontW(int h, int w, int esc, int orient, int weight, DWORD it, DWORD ul, DWORD so, DWORD cs,
                         DWORD op, DWORD cp, DWORD q, DWORD pf, const WCHAR* face) {
    (void)w; (void)esc; (void)orient; (void)it; (void)ul; (void)so; (void)cs; (void)op; (void)cp; (void)q; (void)pf;
    return font_new(h, weight, face);
}
EXPORT HFONT CreateFontA(int h, int w, int esc, int orient, int weight, DWORD it, DWORD ul, DWORD so, DWORD cs,
                         DWORD op, DWORD cp, DWORD q, DWORD pf, const char* face) {
    WCHAR f[32] = {0};
    for (int i = 0; face && face[i] && i < 31; i++) f[i] = (uint8_t)face[i];
    return CreateFontW(h, w, esc, orient, weight, it, ul, so, cs, op, cp, q, pf, f);
}
typedef struct { LONG h, w, esc, orient, weight; BYTE it, ul, so, cs, op, cp, q, pf; } logfont_head_t;
EXPORT HFONT CreateFontIndirectW(const void* lf) {
    const logfont_head_t* l = lf;
    return l ? font_new(l->h, l->weight, (const WCHAR*)((const uint8_t*)lf + sizeof(logfont_head_t))) : NULL;
}
EXPORT HFONT CreateFontIndirectA(const void* lf) {
    const logfont_head_t* l = lf;
    if (!l) return NULL;
    WCHAR f[32] = {0};
    const char* n = (const char*)lf + sizeof(logfont_head_t);
    for (int i = 0; n[i] && i < 31; i++) f[i] = (uint8_t)n[i];
    return font_new(l->h, l->weight, f);
}
EXPORT HFONT CreateFontIndirectExW(const void* e) { return CreateFontIndirectW(e); }

EXPORT HRGN CreateRectRgn(int l, int t, int r, int b) {
    rgn_t* g = (rgn_t*)PxHeapAlloc(sizeof(rgn_t), 1);
    if (!g) return NULL;
    g->h = (ghdr_t){ MAGIC, O_REGION, 0 };
    g->r = (RECT){ l, t, r, b };
    return g;
}
EXPORT HRGN CreateRectRgnIndirect(const RECT* r) { return r ? CreateRectRgn(r->left, r->top, r->right, r->bottom) : NULL; }
EXPORT HRGN CreateRoundRectRgn(int l, int t, int r, int b, int w, int h) { (void)w; (void)h; return CreateRectRgn(l, t, r, b); }
EXPORT HRGN CreateEllipticRgn(int l, int t, int r, int b) { return CreateRectRgn(l, t, r, b); }
EXPORT BOOL SetRectRgn(HRGN h, int l, int t, int r, int b) { rgn_t* g = (rgn_t*)obj(h, O_REGION); if (!g) return FALSE; g->r = (RECT){ l, t, r, b }; return TRUE; }
EXPORT int CombineRgn(HRGN d, HRGN a, HRGN b, int mode) {
    rgn_t *D = (rgn_t*)obj(d, O_REGION), *A = (rgn_t*)obj(a, O_REGION), *B = (rgn_t*)obj(b, O_REGION);
    if (!D || !A) return 0;
    RECT r = A->r;
    if (B && mode == 1) {               // RGN_AND
        if (B->r.left > r.left) r.left = B->r.left;
        if (B->r.top > r.top) r.top = B->r.top;
        if (B->r.right < r.right) r.right = B->r.right;
        if (B->r.bottom < r.bottom) r.bottom = B->r.bottom;
    } else if (B && mode == 2) {        // RGN_OR: the box around both
        if (B->r.left < r.left) r.left = B->r.left;
        if (B->r.top < r.top) r.top = B->r.top;
        if (B->r.right > r.right) r.right = B->r.right;
        if (B->r.bottom > r.bottom) r.bottom = B->r.bottom;
    }
    D->r = r;
    return r.right > r.left && r.bottom > r.top ? 2 : 1;   // SIMPLEREGION : NULLREGION
}
EXPORT int GetRgnBox(HRGN h, RECT* r) { rgn_t* g = (rgn_t*)obj(h, O_REGION); if (!g || !r) return 0; *r = g->r; return 2; }
EXPORT BOOL PtInRegion(HRGN h, int x, int y) { rgn_t* g = (rgn_t*)obj(h, O_REGION); return g && x >= g->r.left && x < g->r.right && y >= g->r.top && y < g->r.bottom; }

EXPORT HGDIOBJ SelectObject(HDC h, HGDIOBJ o) {
    dc_t* d = DC(h);
    ghdr_t* g = obj(o, 0);
    if (!d || !g) return NULL;
    void* old = NULL;
    switch (g->type) {
    case O_BITMAP: {
        if (d->kind != 0) return NULL;
        bmp_t* b = (bmp_t*)g;
        old = d->bm;
        if (d->bm) d->bm->selected = 0;
        d->bm = b;
        b->selected = 1;
        return old;
    }
    case O_BRUSH: old = d->brush; d->brush = (brush_t*)g; return old;
    case O_PEN: old = d->pen; d->pen = (pen_t*)g; return old;
    case O_FONT: old = d->font; d->font = (font_t*)g; return old;
    case O_REGION: {
        rgn_t* r = (rgn_t*)g;
        d->clip = (RECT){ r->r.left + d->ox, r->r.top + d->oy, r->r.right + d->ox, r->r.bottom + d->oy };
        return (HGDIOBJ)(intptr_t)2;
    }
    }
    return NULL;
}
EXPORT int SelectClipRgn(HDC h, HRGN r) {
    dc_t* d = DC(h);
    if (!d) return 0;
    if (!r) { d->clip = (RECT){ 0, 0, 0, 0 }; return 1; }
    SelectObject(h, r);
    return 2;
}
EXPORT int ExtSelectClipRgn(HDC h, HRGN r, int mode) { (void)mode; return SelectClipRgn(h, r); }
EXPORT int IntersectClipRect(HDC h, int l, int t, int r, int b) {
    dc_t* d = DC(h);
    if (!d) return 0;
    RECT n = { l + d->ox, t + d->oy, r + d->ox, b + d->oy };
    if (d->clip.right > d->clip.left) {
        if (d->clip.left > n.left) n.left = d->clip.left;
        if (d->clip.top > n.top) n.top = d->clip.top;
        if (d->clip.right < n.right) n.right = d->clip.right;
        if (d->clip.bottom < n.bottom) n.bottom = d->clip.bottom;
    }
    if (n.right <= n.left) n.right = n.left + 1, n.left = n.right;   // empty but set
    d->clip = n;
    return 2;
}
EXPORT int GetClipBox(HDC h, RECT* r) {
    dc_t* d = DC(h);
    if (!d || !r) return 0;
    RECT b;
    if (!box(d, &b)) { *r = (RECT){ 0, 0, 0, 0 }; return 1; }
    *r = (RECT){ b.left - d->ox, b.top - d->oy, b.right - d->ox, b.bottom - d->oy };
    return 2;
}
EXPORT HGDIOBJ GetCurrentObject(HDC h, UINT type) {
    dc_t* d = DC(h);
    if (!d) return NULL;
    switch (type) { case 1: return d->pen; case 2: return d->brush; case 6: return d->font; case 7: return d->bm; }
    return NULL;
}
EXPORT BOOL DeleteObject(HGDIOBJ o) {
    ghdr_t* g = obj(o, 0);
    if (!g) return FALSE;
    if (g->stock || g->type == O_DC) return TRUE;
    if (g->type == O_BITMAP) {
        bmp_t* b = (bmp_t*)g;
        if (b->selected) return FALSE;
        if (b->own) PxHeapFree(b->bits);
    }
    g->magic = 0;
    PxHeapFree(g);
    return TRUE;
}
EXPORT int GetObjectW(HGDIOBJ o, int n, void* out) {
    ghdr_t* g = obj(o, 0);
    if (!g) return 0;
    if (g->type == O_BITMAP) {
        bmp_t* b = (bmp_t*)g;
        struct { LONG t, w, h, wb; WORD planes, bpp; void* bits; } bm = { 0, b->w, b->h2, b->stride, 1, (WORD)b->bpp, b->bits };
        if (!out) return sizeof bm;
        if (n < (int)sizeof bm) return 0;
        pxw_memcpy(out, &bm, sizeof bm);
        if (n >= (int)(sizeof bm + sizeof(BITMAPINFOHEADER))) {       // DIBSECTION
            BITMAPINFOHEADER* h = (BITMAPINFOHEADER*)((uint8_t*)out + sizeof bm);
            pxw_memset(h, 0, sizeof *h);
            h->biSize = 40; h->biWidth = b->w; h->biHeight = b->flip ? b->h2 : -b->h2;
            h->biPlanes = 1; h->biBitCount = (WORD)b->bpp;
            return n >= 104 ? 104 : (int)(sizeof bm + sizeof *h);
        }
        return sizeof bm;
    }
    if (g->type == O_BRUSH) {
        struct { UINT style; COLORREF c; ULONG_PTR hatch; } lb = { ((brush_t*)g)->null ? 1u : 0u, ((brush_t*)g)->c, 0 };
        if (!out) return sizeof lb;
        if (n < (int)sizeof lb) return 0;
        pxw_memcpy(out, &lb, sizeof lb);
        return sizeof lb;
    }
    if (g->type == O_PEN) {
        struct { UINT style; POINT w; COLORREF c; } lp = { ((pen_t*)g)->null ? 5u : 0u, { ((pen_t*)g)->width, 0 }, ((pen_t*)g)->c };
        if (!out) return sizeof lp;
        if (n < (int)sizeof lp) return 0;
        pxw_memcpy(out, &lp, sizeof lp);
        return sizeof lp;
    }
    if (g->type == O_FONT) {
        uint8_t lf[92] = {0};
        logfont_head_t* l = (logfont_head_t*)lf;
        l->h = -((font_t*)g)->height; l->weight = ((font_t*)g)->weight;
        pxw_memcpy(lf + sizeof *l, ((font_t*)g)->face, 64);
        if (!out) return 92;
        if (n > 92) n = 92;
        pxw_memcpy(out, lf, (size_t)n);
        return n;
    }
    return 0;
}
EXPORT int GetObjectA(HGDIOBJ o, int n, void* out) {
    ghdr_t* g = obj(o, 0);
    if (g && g->type == O_FONT) {
        uint8_t lf[60] = {0};
        logfont_head_t* l = (logfont_head_t*)lf;
        l->h = -((font_t*)g)->height; l->weight = ((font_t*)g)->weight;
        for (int i = 0; i < 31 && ((font_t*)g)->face[i]; i++) lf[sizeof *l + i] = (uint8_t)((font_t*)g)->face[i];
        if (!out) return 60;
        if (n > 60) n = 60;
        pxw_memcpy(out, lf, (size_t)n);
        return n;
    }
    return GetObjectW(o, n, out);
}
EXPORT DWORD GetObjectType(HGDIOBJ o) {
    ghdr_t* g = obj(o, 0);
    if (!g) return 0;
    static const DWORD t[] = { 0, 3, 7, 2, 1, 6, 8, 5 };   // OBJ_DC OBJ_BITMAP OBJ_BRUSH OBJ_PEN OBJ_FONT OBJ_REGION OBJ_PAL
    if (g->type == O_DC) return ((dc_t*)g)->kind == 0 ? 10 : 3;   // OBJ_MEMDC
    return t[g->type];
}

// --- DC state -----------------------------------------------------------------------------

EXPORT COLORREF SetTextColor(HDC h, COLORREF c) { dc_t* d = DC(h); if (!d) return 0xFFFFFFFF; COLORREF o = d->text; d->text = c & 0xFFFFFF; return o; }
EXPORT COLORREF GetTextColor(HDC h) { dc_t* d = DC(h); return d ? d->text : 0; }
EXPORT COLORREF SetBkColor(HDC h, COLORREF c) { dc_t* d = DC(h); if (!d) return 0xFFFFFFFF; COLORREF o = d->bk; d->bk = c & 0xFFFFFF; return o; }
EXPORT COLORREF GetBkColor(HDC h) { dc_t* d = DC(h); return d ? d->bk : 0; }
EXPORT int SetBkMode(HDC h, int m) { dc_t* d = DC(h); if (!d) return 0; int o = d->bkmode; d->bkmode = m; return o; }
EXPORT int GetBkMode(HDC h) { dc_t* d = DC(h); return d ? d->bkmode : 0; }
EXPORT COLORREF SetDCBrushColor(HDC h, COLORREF c) { dc_t* d = DC(h); if (!d) return 0xFFFFFFFF; COLORREF o = d->dcbrush; d->dcbrush = c & 0xFFFFFF; return o; }
EXPORT COLORREF SetDCPenColor(HDC h, COLORREF c) { dc_t* d = DC(h); if (!d) return 0xFFFFFFFF; COLORREF o = d->dcpen; d->dcpen = c & 0xFFFFFF; return o; }
EXPORT COLORREF GetDCBrushColor(HDC h) { dc_t* d = DC(h); return d ? d->dcbrush : 0; }
EXPORT COLORREF GetDCPenColor(HDC h) { dc_t* d = DC(h); return d ? d->dcpen : 0; }
EXPORT int SetROP2(HDC h, int r) { dc_t* d = DC(h); if (!d) return 0; int o = d->rop2; d->rop2 = r; return o; }
EXPORT int GetROP2(HDC h) { dc_t* d = DC(h); return d ? d->rop2 : 0; }
EXPORT UINT SetTextAlign(HDC h, UINT a) { dc_t* d = DC(h); if (!d) return 0xFFFFFFFF; UINT o = (UINT)d->align; d->align = (int)a; return o; }
EXPORT UINT GetTextAlign(HDC h) { dc_t* d = DC(h); return d ? (UINT)d->align : 0; }
EXPORT int SetStretchBltMode(HDC h, int m) { dc_t* d = DC(h); if (!d) return 0; int o = d->stretch; d->stretch = m; return o; }
EXPORT int GetStretchBltMode(HDC h) { dc_t* d = DC(h); return d ? d->stretch : 0; }
EXPORT int SetMapMode(HDC h, int m) { dc_t* d = DC(h); if (!d) return 0; int o = d->mapmode; d->mapmode = m; return o; }
EXPORT int GetMapMode(HDC h) { dc_t* d = DC(h); return d ? d->mapmode : 0; }
EXPORT int SetGraphicsMode(HDC h, int m) { (void)h; (void)m; return 1; }
EXPORT int SetPolyFillMode(HDC h, int m) { (void)h; (void)m; return 1; }
EXPORT BOOL SetBrushOrgEx(HDC h, int x, int y, POINT* p) { (void)h; (void)x; (void)y; if (p) *p = (POINT){ 0, 0 }; return TRUE; }
EXPORT int SetTextCharacterExtra(HDC h, int e) { (void)h; (void)e; return 0; }
EXPORT DWORD SetLayout(HDC h, DWORD l) { (void)h; (void)l; return 0; }
EXPORT DWORD GetLayout(HDC h) { (void)h; return 0; }
EXPORT BOOL GdiFlush(void) { return TRUE; }
EXPORT DWORD GdiSetBatchLimit(DWORD n) { (void)n; return 1; }

EXPORT BOOL SetViewportOrgEx(HDC h, int x, int y, POINT* p) {
    dc_t* d = DC(h);
    if (!d) return FALSE;
    if (p) *p = (POINT){ d->ox, d->oy };
    d->ox = x; d->oy = y;
    return TRUE;
}
EXPORT BOOL GetViewportOrgEx(HDC h, POINT* p) { dc_t* d = DC(h); if (!d || !p) return FALSE; *p = (POINT){ d->ox, d->oy }; return TRUE; }
EXPORT BOOL SetWindowOrgEx(HDC h, int x, int y, POINT* p) {
    dc_t* d = DC(h);
    if (!d) return FALSE;
    if (p) *p = (POINT){ -d->ox, -d->oy };
    d->ox = -x; d->oy = -y;
    return TRUE;
}
EXPORT BOOL GetWindowOrgEx(HDC h, POINT* p) { dc_t* d = DC(h); if (!d || !p) return FALSE; *p = (POINT){ -d->ox, -d->oy }; return TRUE; }
EXPORT BOOL OffsetViewportOrgEx(HDC h, int x, int y, POINT* p) { dc_t* d = DC(h); if (!d) return FALSE; if (p) *p = (POINT){ d->ox, d->oy }; d->ox += x; d->oy += y; return TRUE; }
EXPORT BOOL SetViewportExtEx(HDC h, int x, int y, SIZE* s) { (void)h; (void)x; (void)y; if (s) *s = (SIZE){ 1, 1 }; return TRUE; }
EXPORT BOOL SetWindowExtEx(HDC h, int x, int y, SIZE* s) { (void)h; (void)x; (void)y; if (s) *s = (SIZE){ 1, 1 }; return TRUE; }
EXPORT BOOL DPtoLP(HDC h, POINT* p, int n) { dc_t* d = DC(h); if (!d) return FALSE; for (int i = 0; i < n; i++) { p[i].x -= d->ox; p[i].y -= d->oy; } return TRUE; }
EXPORT BOOL LPtoDP(HDC h, POINT* p, int n) { dc_t* d = DC(h); if (!d) return FALSE; for (int i = 0; i < n; i++) { p[i].x += d->ox; p[i].y += d->oy; } return TRUE; }

EXPORT int SaveDC(HDC h) {
    dc_t* d = DC(h);
    if (!d || d->saved >= 4) return 0;
    d->save[d->saved].b = d->brush; d->save[d->saved].p = d->pen; d->save[d->saved].f = d->font;
    d->save[d->saved].t = d->text; d->save[d->saved].bk = d->bk; d->save[d->saved].bkmode = d->bkmode;
    d->save[d->saved].ox = d->ox; d->save[d->saved].oy = d->oy; d->save[d->saved].clip = d->clip;
    return ++d->saved;
}
EXPORT BOOL RestoreDC(HDC h, int n) {
    dc_t* d = DC(h);
    if (!d || !d->saved) return FALSE;
    int i = n < 0 ? d->saved + n : n - 1;
    if (i < 0 || i >= d->saved) return FALSE;
    d->brush = d->save[i].b; d->pen = d->save[i].p; d->font = d->save[i].f;
    d->text = d->save[i].t; d->bk = d->save[i].bk; d->bkmode = d->save[i].bkmode;
    d->ox = d->save[i].ox; d->oy = d->save[i].oy; d->clip = d->save[i].clip;
    d->saved = i;
    return TRUE;
}

EXPORT int GetDeviceCaps(HDC h, int i) {
    (void)h;
    switch (i) {
    case 8: return 1280;         // HORZRES
    case 10: return 800;         // VERTRES
    case 4: return 338;          // HORZSIZE mm
    case 6: return 211;          // VERTSIZE
    case 12: return 32;          // BITSPIXEL
    case 14: return 1;           // PLANES
    case 24: return -1;          // NUMCOLORS
    case 88: case 90: return 96; // LOGPIXELSX/Y
    case 116: return 60;         // VREFRESH
    case 117: return 1280;       // DESKTOPVERTRES... (DESKTOPHORZRES 118)
    case 118: return 1280;
    case 38: return 0x7E99;      // RASTERCAPS: bitblt, stretch, DIB to device...
    case 2: return 0x0400;       // TECHNOLOGY: DT_RASDISPLAY (1) is what programs want... keep raster display
    case 104: return 0;          // SIZEPALETTE
    }
    return 0;
}

// --- Blits -------------------------------------------------------------------------------------

static uint32_t rop3(DWORD rop, uint32_t s, uint32_t d, uint32_t p) {
    switch (rop) {
    case 0x00CC0020: return s;                  // SRCCOPY
    case 0x00EE0086: return s | d;              // SRCPAINT
    case 0x008800C6: return s & d;              // SRCAND
    case 0x00660046: return s ^ d;              // SRCINVERT
    case 0x00440328: return s & ~d;             // SRCERASE
    case 0x00330008: return ~s;                 // NOTSRCCOPY
    case 0x001100A6: return ~(s | d);           // NOTSRCERASE
    case 0x00C000CA: return s & p;              // MERGECOPY
    case 0x00BB0226: return ~s | d;             // MERGEPAINT
    case 0x00F00021: return p;                  // PATCOPY
    case 0x005A0049: return p ^ d;              // PATINVERT
    case 0x00550009: return ~d;                 // DSTINVERT
    case 0x00000042: return 0;                  // BLACKNESS
    case 0x00FF0062: return 0xFFFFFF;           // WHITENESS
    case 0x00AA0029: return d;                  // NOP
    }
    return s;
}

static uint32_t brush_px(dc_t* d) {
    if (!d->brush || d->brush->null) return 0;
    return px_of(d->brush == &dc_brush_obj ? d->dcbrush : d->brush->c);
}

// src (or NULL for a pattern or a constant) scaled into dst's rectangle
static BOOL blit(dc_t* d, int dx, int dy, int dw, int dh, const bmp_t* s, int sx, int sy, int sw, int sh, DWORD rop) {
    RECT b;
    if (!d || !box(d, &b) || !dw || !dh) return d != NULL;
    dx += d->ox; dy += d->oy;
    // negative sizes mirror
    int mirx = 0, miry = 0;
    if (dw < 0) { dx += dw; dw = -dw; mirx ^= 1; }
    if (dh < 0) { dy += dh; dh = -dh; miry ^= 1; }
    if (sw < 0) { sx += sw; sw = -sw; mirx ^= 1; }
    if (sh < 0) { sy += sh; sh = -sh; miry ^= 1; }
    if (!sw || !sh) { sw = dw; sh = dh; }
    int x0 = dx < b.left ? b.left : dx, y0 = dy < b.top ? b.top : dy;
    int x1 = dx + dw > b.right ? b.right : dx + dw, y1 = dy + dh > b.bottom ? b.bottom : dy + dh;
    if (x1 <= x0 || y1 <= y0) return TRUE;
    uint32_t pat = brush_px(d);
    bmp_t* m = d->bm;
    int plain = s && rop == 0x00CC0020 && m->bpp == 32;
    uint64_t fx = ((uint64_t)sw << 16) / (uint64_t)dw, fy = ((uint64_t)sh << 16) / (uint64_t)dh;
    for (int y = y0; y < y1; y++) {
        int ry = (int)(((uint64_t)(y - dy) * fy) >> 16);
        if (miry) ry = sh - 1 - ry;
        int srow = sy + ry;
        uint32_t* out = m->bpp == 32 ? (uint32_t*)row(m, y) : NULL;
        if (s && (srow < 0 || srow >= s->h2)) continue;
        if (plain && s->bpp == 32 && !s->mask[0] && sw == dw && !mirx) {
            int from = sx + (x0 - dx), n = x1 - x0, lead = 0;
            if (from < 0) { lead = -from; from = 0; }
            if (from + (n - lead) > s->w) n = s->w - from + lead;
            if (n > lead) {
                const uint32_t* in = (const uint32_t*)row(s, srow) + from;
                uint32_t* o = out + x0 + lead;
                for (int i = 0; i < n - lead; i++) o[i] = in[i] & 0xFFFFFF;
            }
            continue;
        }
        for (int x = x0; x < x1; x++) {
            uint32_t sp = 0;
            if (s) {
                int rx = (int)(((uint64_t)(x - dx) * fx) >> 16);
                if (mirx) rx = sw - 1 - rx;
                int scol = sx + rx;
                if (scol < 0 || scol >= s->w) continue;
                sp = get_px(s, scol, srow);
            }
            if (plain) { out[x] = sp; continue; }
            uint32_t dp = get_px(m, x, y);
            put_px(m, x, y, rop3(rop, sp, dp, pat) & 0xFFFFFF);
        }
    }
    dirty(d, x0, y0, x1, y1);
    return TRUE;
}

EXPORT BOOL BitBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, DWORD rop) {
    dc_t* d = DC(hd);
    dc_t* s = DC(hs);
    if (!d) return FALSE;
    if (s && s->bm && s->kind != 2) return blit(d, x, y, w, h, s->bm, sx + s->ox, sy + s->oy, w, h, rop);
    return blit(d, x, y, w, h, NULL, 0, 0, w, h, rop);
}
EXPORT BOOL StretchBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, DWORD rop) {
    dc_t* d = DC(hd);
    dc_t* s = DC(hs);
    if (!d) return FALSE;
    if (s && s->bm && s->kind != 2) return blit(d, x, y, w, h, s->bm, sx + s->ox, sy + s->oy, sw, sh, rop);
    return blit(d, x, y, w, h, NULL, 0, 0, w, h, rop);
}
EXPORT BOOL PatBlt(HDC hd, int x, int y, int w, int h, DWORD rop) { return blit(DC(hd), x, y, w, h, NULL, 0, 0, w, h, rop); }
EXPORT BOOL MaskBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, HBITMAP m, int mx, int my, DWORD rop) {
    (void)m; (void)mx; (void)my; return BitBlt(hd, x, y, w, h, hs, sx, sy, rop & 0xFFFFFF ? 0x00CC0020 : rop);
}
// msimg32's calls are here too (MSIMG32.DLL forwards nothing yet): the colour key
EXPORT BOOL GdiTransparentBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, UINT key) {
    dc_t* d = DC(hd);
    dc_t* s = DC(hs);
    RECT b;
    if (!d || !s || !s->bm || !box(d, &b) || w <= 0 || h <= 0 || sw <= 0 || sh <= 0) return FALSE;
    uint32_t k = px_of(key);
    int ox = x + d->ox, oy = y + d->oy;
    for (int j = 0; j < h; j++) {
        int yy = oy + j;
        if (yy < b.top || yy >= b.bottom) continue;
        int syy = sy + j * sh / h;
        if (syy < 0 || syy >= s->bm->h2) continue;
        for (int i = 0; i < w; i++) {
            int xx = ox + i;
            if (xx < b.left || xx >= b.right) continue;
            int sxx = sx + i * sw / w;
            if (sxx < 0 || sxx >= s->bm->w) continue;
            uint32_t p = get_px(s->bm, sxx, syy);
            if (p != k) put_px(d->bm, xx, yy, p);
        }
    }
    dirty(d, ox < b.left ? b.left : ox, oy < b.top ? b.top : oy, ox + w > b.right ? b.right : ox + w, oy + h > b.bottom ? b.bottom : oy + h);
    return TRUE;
}
EXPORT BOOL GdiAlphaBlend(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, DWORD fn) {
    dc_t* d = DC(hd);
    dc_t* s = DC(hs);
    RECT b;
    if (!d || !s || !s->bm || !box(d, &b) || w <= 0 || h <= 0 || sw <= 0 || sh <= 0) return FALSE;
    uint32_t ca = (fn >> 16) & 255;             // SourceConstantAlpha
    int per = (fn >> 24) & 1;                   // AC_SRC_ALPHA: premultiplied alpha in the source
    int ox = x + d->ox, oy = y + d->oy;
    for (int j = 0; j < h; j++) {
        int yy = oy + j;
        if (yy < b.top || yy >= b.bottom) continue;
        int syy = sy + j * sh / h;
        if (syy < 0 || syy >= s->bm->h2) continue;
        for (int i = 0; i < w; i++) {
            int xx = ox + i;
            if (xx < b.left || xx >= b.right) continue;
            int sxx = sx + i * sw / w;
            if (sxx < 0 || sxx >= s->bm->w) continue;
            uint32_t sp = s->bm->bpp == 32 ? ((const uint32_t*)row(s->bm, syy))[sxx] : get_px(s->bm, sxx, syy) | 0xFF000000u;
            uint32_t dp = get_px(d->bm, xx, yy);
            uint32_t a = per ? ((sp >> 24) * ca + 127) / 255 : ca;
            uint32_t out = 0;
            for (int c = 0; c < 24; c += 8) {
                uint32_t sc = (sp >> c) & 255, dc = (dp >> c) & 255;
                uint32_t v = per ? (sc * ca + 127) / 255 + dc * (255 - a) / 255 : (sc * a + dc * (255 - a)) / 255;
                out |= (v > 255 ? 255 : v) << c;
            }
            put_px(d->bm, xx, yy, out);
        }
    }
    dirty(d, ox < b.left ? b.left : ox, oy < b.top ? b.top : oy, ox + w > b.right ? b.right : ox + w, oy + h > b.bottom ? b.bottom : oy + h);
    return TRUE;
}

// a program's DIB bits described as a bitmap (not copied)
static int dib_view(bmp_t* v, const void* bits, const BITMAPINFO* bi) {
    if (!bits || !bi) return 0;
    const BITMAPINFOHEADER* h = &bi->bmiHeader;
    int bpp = h->biBitCount;
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return 0;
    pxw_memset(v, 0, sizeof *v);
    v->w = h->biWidth;
    v->h2 = h->biHeight < 0 ? -h->biHeight : h->biHeight;
    v->flip = h->biHeight > 0;
    v->bpp = bpp;
    v->stride = ((v->w * bpp + 31) / 32) * 4;
    v->bits = (uint8_t*)bits;
    colors_from(v, bi);
    return v->w > 0 && v->h2 > 0;
}

// The usual way a game shows its picture: its own pixels, scaled to the window
EXPORT int StretchDIBits(HDC hd, int x, int y, int w, int h, int sx, int sy, int sw, int sh,
                         const void* bits, const BITMAPINFO* bi, UINT usage, DWORD rop) {
    (void)usage;
    static bmp_t v;
    if (!dib_view(&v, bits, bi)) return 0;
    // sx, sy count from the bitmap's bottom left for bottom-up bitmaps
    int top = v.flip ? v.h2 - sy - (sh < 0 ? -sh : sh) : sy;
    if (!blit(DC(hd), x, y, w, h, &v, sx, top, sw, sh, rop)) return 0;
    return sh < 0 ? -sh : sh;
}
EXPORT int SetDIBitsToDevice(HDC hd, int x, int y, DWORD w, DWORD h, int sx, int sy, UINT start, UINT lines,
                             const void* bits, const BITMAPINFO* bi, UINT usage) {
    (void)usage;
    static bmp_t v;
    if (!dib_view(&v, bits, bi)) return 0;
    // the bits hold `lines` scan lines starting at `start` (from the bottom for bottom-up)
    if (lines && (int)lines < v.h2) {
        if (v.flip) { v.h2 = (int)lines; sy -= (int)start; }
        else { v.h2 = (int)lines; sy -= (int)start; }
    }
    int top = v.flip ? v.h2 - sy - (int)h : sy;
    if (!blit(DC(hd), x, y, (int)w, (int)h, &v, sx, top, (int)w, (int)h, 0x00CC0020)) return 0;
    return (int)(lines ? lines : h);
}
EXPORT int SetDIBits(HDC hd, HBITMAP hb, UINT start, UINT lines, const void* bits, const BITMAPINFO* bi, UINT usage) {
    (void)hd; (void)usage;
    bmp_t* b = (bmp_t*)obj(hb, O_BITMAP);
    bmp_t v;
    if (!b || !dib_view(&v, bits, bi)) return 0;
    for (UINT i = 0; i < lines; i++) {
        int vy = v.flip ? v.h2 - 1 - (int)(start + i) : (int)(start + i);    // the bitmap's row (top = 0)
        int by = v.flip ? b->h2 - 1 - (int)(start + i) : (int)(start + i);
        if (vy < 0 || vy >= v.h2 || by < 0 || by >= b->h2) continue;
        for (int x = 0; x < b->w && x < v.w; x++) put_px(b, x, by, get_px(&v, x, vy));
    }
    return (int)lines;
}
EXPORT HBITMAP CreateDIBitmap(HDC h, const BITMAPINFOHEADER* hd, DWORD init, const void* data, const BITMAPINFO* bi, UINT usage) {
    if (!hd) return NULL;
    int hh = hd->biHeight < 0 ? -hd->biHeight : hd->biHeight;
    bmp_t* b = bmp_new(hd->biWidth, hh, 32, 0, NULL);
    if (b && (init & 4) && data && bi) SetDIBits(h, b, 0, (UINT)hh, data, bi, usage);
    return b;
}
EXPORT int GetDIBits(HDC hd, HBITMAP hb, UINT start, UINT lines, void* bits, BITMAPINFO* bi, UINT usage) {
    (void)hd; (void)usage;
    bmp_t* b = (bmp_t*)obj(hb, O_BITMAP);
    if (!b || !bi) return 0;
    BITMAPINFOHEADER* h = &bi->bmiHeader;
    if (!bits) {                              // fill in the header only
        h->biWidth = b->w; h->biHeight = b->flip ? b->h2 : -b->h2;
        if (!h->biBitCount) h->biBitCount = 32;
        h->biPlanes = 1;
        h->biSizeImage = (DWORD)(((b->w * h->biBitCount + 31) / 32) * 4 * b->h2);
        return 1;
    }
    bmp_t v;
    if (!dib_view(&v, bits, bi) || (v.bpp != 32 && v.bpp != 24)) return 0;
    for (UINT i = 0; i < lines; i++) {
        int vy = v.flip ? v.h2 - 1 - (int)(start + i) : (int)(start + i);
        int by = v.flip ? b->h2 - 1 - (int)(start + i) : (int)(start + i);
        if (vy < 0 || vy >= v.h2 || by < 0 || by >= b->h2) continue;
        for (int x = 0; x < b->w && x < v.w; x++) put_px(&v, x, vy, get_px(b, x, by));
    }
    return (int)lines;
}
EXPORT LONG GetBitmapBits(HBITMAP hb, LONG n, void* out) {
    bmp_t* b = (bmp_t*)obj(hb, O_BITMAP);
    if (!b || !out) return 0;
    LONG all = (LONG)(b->stride * b->h2);
    if (n > all) n = all;
    pxw_memcpy(out, b->bits, (size_t)n);
    return n;
}
EXPORT LONG SetBitmapBits(HBITMAP hb, DWORD n, const void* in) {
    bmp_t* b = (bmp_t*)obj(hb, O_BITMAP);
    if (!b || !in) return 0;
    DWORD all = (DWORD)(b->stride * b->h2);
    if (n > all) n = all;
    pxw_memcpy(b->bits, in, n);
    return (LONG)n;
}
EXPORT UINT SetDIBColorTable(HDC hd, UINT start, UINT n, const RGBQUAD* q) {
    dc_t* d = DC(hd);
    if (!d || !d->bm || !q) return 0;
    for (UINT i = 0; i < n && start + i < 256; i++)
        d->bm->pal[start + i] = ((uint32_t)q[i].rgbRed << 16) | ((uint32_t)q[i].rgbGreen << 8) | q[i].rgbBlue;
    return n;
}
EXPORT UINT GetDIBColorTable(HDC hd, UINT start, UINT n, RGBQUAD* q) {
    dc_t* d = DC(hd);
    if (!d || !d->bm || !q) return 0;
    for (UINT i = 0; i < n && start + i < 256; i++) {
        uint32_t p = d->bm->pal[start + i];
        q[i] = (RGBQUAD){ (BYTE)p, (BYTE)(p >> 8), (BYTE)(p >> 16), 0 };
    }
    return n;
}

// --- Shapes ---------------------------------------------------------------------------------

static uint32_t pen_px(dc_t* d) { return px_of(d->pen == &dc_pen_obj ? d->dcpen : d->pen->c); }

EXPORT int PxFillRect(HDC h, const RECT* r, HBRUSH hb) {
    dc_t* d = DC(h);
    if (!d || !r) return 0;
    uint32_t c;
    if ((uintptr_t)hb > 0 && (uintptr_t)hb <= 31) c = px_of(PxSysColor((int)(uintptr_t)hb - 1));
    else {
        brush_t* b = (brush_t*)obj(hb, O_BRUSH);
        if (!b) return 0;
        if (b->null) return 1;
        c = px_of(b == &dc_brush_obj ? d->dcbrush : b->c);
    }
    fill_dev(d, r->left + d->ox, r->top + d->oy, r->right + d->ox, r->bottom + d->oy, c, 13);
    return 1;
}
EXPORT int PxFrameRect(HDC h, const RECT* r, HBRUSH hb) {
    if (!r) return 0;
    RECT a = { r->left, r->top, r->right, r->top + 1 }, b = { r->left, r->bottom - 1, r->right, r->bottom };
    RECT c = { r->left, r->top, r->left + 1, r->bottom }, e = { r->right - 1, r->top, r->right, r->bottom };
    return PxFillRect(h, &a, hb) && PxFillRect(h, &b, hb) && PxFillRect(h, &c, hb) && PxFillRect(h, &e, hb);
}

static void hline(dc_t* d, const RECT* b, int x0, int x1, int y, uint32_t c) {
    if (y < b->top || y >= b->bottom) return;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    for (int x = x0; x <= x1; x++) plot(d, b, x, y, c);
}

static void line_dev(dc_t* d, int x0, int y0, int x1, int y1, int last) {
    RECT b;
    if (!box(d, &b) || !d->pen || d->pen->null) return;
    uint32_t c = pen_px(d);
    int dx = x1 - x0 < 0 ? x0 - x1 : x1 - x0, sx = x0 < x1 ? 1 : -1;
    int dy = -(y1 - y0 < 0 ? y0 - y1 : y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy, wpen = d->pen->width, half = wpen / 2;
    for (;;) {
        if (x0 == x1 && y0 == y1 && !last) break;
        if (wpen <= 1) plot(d, &b, x0, y0, c);
        else for (int j = -half; j < wpen - half; j++) for (int i = -half; i < wpen - half; i++) plot(d, &b, x0 + i, y0 + j, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

EXPORT BOOL MoveToEx(HDC h, int x, int y, POINT* p) { dc_t* d = DC(h); if (!d) return FALSE; if (p) *p = (POINT){ d->px, d->py }; d->px = x; d->py = y; return TRUE; }
EXPORT BOOL LineTo(HDC h, int x, int y) {
    dc_t* d = DC(h);
    if (!d) return FALSE;
    line_dev(d, d->px + d->ox, d->py + d->oy, x + d->ox, y + d->oy, 0);
    d->px = x; d->py = y;
    return TRUE;
}
EXPORT BOOL Polyline(HDC h, const POINT* p, int n) {
    dc_t* d = DC(h);
    if (!d || n < 2) return FALSE;
    for (int i = 1; i < n; i++) line_dev(d, p[i-1].x + d->ox, p[i-1].y + d->oy, p[i].x + d->ox, p[i].y + d->oy, i == n - 1);
    return TRUE;
}
EXPORT BOOL PolylineTo(HDC h, const POINT* p, DWORD n) { dc_t* d = DC(h); if (!d) return FALSE; for (DWORD i = 0; i < n; i++) LineTo(h, p[i].x, p[i].y); return TRUE; }

EXPORT BOOL Rectangle(HDC h, int l, int t, int r, int b) {
    dc_t* d = DC(h);
    if (!d) return FALSE;
    if (d->brush && !d->brush->null) fill_dev(d, l + d->ox + 1, t + d->oy + 1, r + d->ox - 1, b + d->oy - 1, brush_px(d), d->rop2);
    if (d->pen && !d->pen->null) {
        int L = l + d->ox, T = t + d->oy, R = r + d->ox - 1, B = b + d->oy - 1;
        line_dev(d, L, T, R, T, 1); line_dev(d, R, T, R, B, 1); line_dev(d, R, B, L, B, 1); line_dev(d, L, B, L, T, 1);
    } else if (d->brush && !d->brush->null) fill_dev(d, l + d->ox, t + d->oy, r + d->ox, b + d->oy, brush_px(d), d->rop2);
    return TRUE;
}
EXPORT BOOL RoundRect(HDC h, int l, int t, int r, int b, int w, int hh) { (void)w; (void)hh; return Rectangle(h, l, t, r, b); }

EXPORT BOOL Ellipse(HDC h, int l, int t, int r, int b) {
    dc_t* d = DC(h);
    RECT bx;
    if (!d || !box(d, &bx)) return d != NULL;
    double cx = (l + r - 1) / 2.0 + d->ox, cy = (t + b - 1) / 2.0 + d->oy, rx = (r - l) / 2.0, ry = (b - t) / 2.0;
    if (rx <= 0 || ry <= 0) return TRUE;
    int fill = d->brush && !d->brush->null, pen = d->pen && !d->pen->null;
    uint32_t fc = brush_px(d), pc = pen ? pen_px(d) : 0;
    int prev_x0 = 0, prev_x1 = -1;
    for (int y = t + d->oy; y < b + d->oy; y++) {
        double ny = (y + 0.5 - cy - 0.5) / ry;
        double k = 1 - ny * ny;
        if (k < 0) continue;
        // sqrt by Newton (no libm here)
        double s = k, g = k > 0 ? k : 0;
        if (g > 0) { for (int i = 0; i < 20; i++) g = 0.5 * (g + s / g); }
        int x0 = (int)(cx - rx * g + 0.5), x1 = (int)(cx + rx * g + 0.5);
        if (fill) hline(d, &bx, x0, x1, y, fc);
        if (pen) {
            plot(d, &bx, x0, y, pc); plot(d, &bx, x1, y, pc);
            if (prev_x1 >= 0) {
                for (int x = x0; x < prev_x0; x++) plot(d, &bx, x, y, pc);
                for (int x = prev_x1 + 1; x <= x1; x++) plot(d, &bx, x, y, pc);
                for (int x = prev_x0; x < x0; x++) plot(d, &bx, x, y - 1, pc);
                for (int x = x1 + 1; x <= prev_x1; x++) plot(d, &bx, x, y - 1, pc);
            } else hline(d, &bx, x0, x1, y, pc);
        }
        prev_x0 = x0; prev_x1 = x1;
    }
    if (pen && prev_x1 >= 0) hline(d, &bx, prev_x0, prev_x1, b + d->oy - 1, pc);
    return TRUE;
}

EXPORT BOOL Polygon(HDC h, const POINT* p, int n) {
    dc_t* d = DC(h);
    RECT bx;
    if (!d || n < 2 || !box(d, &bx)) return d != NULL;
    if (d->brush && !d->brush->null) {
        int ymin = p[0].y, ymax = p[0].y;
        for (int i = 1; i < n; i++) { if (p[i].y < ymin) ymin = p[i].y; if (p[i].y > ymax) ymax = p[i].y; }
        uint32_t c = brush_px(d);
        for (int y = ymin; y < ymax; y++) {
            int xs[64], k = 0;
            for (int i = 0; i < n && k < 64; i++) {
                POINT a = p[i], b = p[(i + 1) % n];
                if ((a.y <= y && b.y > y) || (b.y <= y && a.y > y))
                    xs[k++] = a.x + (int)((long long)(y - a.y) * (b.x - a.x) / (b.y - a.y));
            }
            for (int i = 1; i < k; i++) for (int j = i; j > 0 && xs[j] < xs[j-1]; j--) { int t = xs[j]; xs[j] = xs[j-1]; xs[j-1] = t; }
            for (int i = 0; i + 1 < k; i += 2) hline(d, &bx, xs[i] + d->ox, xs[i+1] + d->ox - 1, y + d->oy, c);
        }
    }
    for (int i = 0; i < n; i++) line_dev(d, p[i].x + d->ox, p[i].y + d->oy, p[(i + 1) % n].x + d->ox, p[(i + 1) % n].y + d->oy, 0);
    return TRUE;
}

EXPORT COLORREF SetPixel(HDC h, int x, int y, COLORREF c) {
    dc_t* d = DC(h);
    RECT b;
    if (!d || !box(d, &b)) return 0xFFFFFFFF;
    x += d->ox; y += d->oy;
    if (x < b.left || y < b.top || x >= b.right || y >= b.bottom) return 0xFFFFFFFF;
    put_px(d->bm, x, y, px_of(c));
    dirty(d, x, y, x + 1, y + 1);
    return c & 0xFFFFFF;
}
EXPORT BOOL SetPixelV(HDC h, int x, int y, COLORREF c) { return SetPixel(h, x, y, c) != 0xFFFFFFFF; }
EXPORT COLORREF GetPixel(HDC h, int x, int y) {
    dc_t* d = DC(h);
    if (!d || !d->bm || d->kind == 2) return 0xFFFFFFFF;
    x += d->ox; y += d->oy;
    if (x < 0 || y < 0 || x >= d->bm->w || y >= d->bm->h2) return 0xFFFFFFFF;
    return cr_of(get_px(d->bm, x, y));
}

// --- Text -------------------------------------------------------------------------------------

static int cell_w(dc_t* d) { return 8 * (d->font ? d->font->scale : 1); }
static int cell_h(dc_t* d) { return 16 * (d->font ? d->font->scale : 1); }

static void glyph(dc_t* d, const RECT* b, int x, int y, WCHAR ch, uint32_t fg, int bold) {
    int s = d->font ? d->font->scale : 1;
    if (ch < 32 || ch > 126) ch = ch == 0xB7 ? '.' : '?';
    const uint8_t* g = font8x8[ch - 32];
    for (int r = 0; r < 16 * s; r++) {
        uint8_t bits = g[r / (2 * s)];
        for (int c = 0; c < 8 * s; c++) {
            int on = (bits >> (7 - c / s)) & 1;
            if (!on && bold && c >= s) on = (bits >> (7 - (c - s) / s)) & 1;
            if (on) plot(d, b, x + c, y + r, fg);
        }
    }
}

static BOOL text_out(dc_t* d, int x, int y, const WCHAR* s, int n, const RECT* opaque_rect) {
    RECT b;
    if (!d) return FALSE;
    if (opaque_rect) fill_dev(d, opaque_rect->left + d->ox, opaque_rect->top + d->oy, opaque_rect->right + d->ox, opaque_rect->bottom + d->oy, px_of(d->bk), 13);
    if (!box(d, &b)) return TRUE;
    int cw = cell_w(d), ch = cell_h(d);
    if (d->align & 1) { x = d->px; d->px += n * cw; }     // TA_UPDATECP
    int align = d->align & 6;
    if (align == 2) x -= n * cw;                          // TA_RIGHT
    else if (align == 6) x -= n * cw / 2;                 // TA_CENTER
    if ((d->align & 24) == 8) y -= ch;                    // TA_BOTTOM
    else if ((d->align & 24) == 24) y -= ch * 3 / 4;      // TA_BASELINE
    x += d->ox; y += d->oy;
    if (d->bkmode == 2 && !opaque_rect) fill_dev(d, x, y, x + n * cw, y + ch, px_of(d->bk), 13);
    uint32_t fg = px_of(d->text);
    int bold = d->font && d->font->weight >= 600;
    for (int i = 0; i < n; i++) glyph(d, &b, x + i * cw, y, s[i], fg, bold);
    return TRUE;
}

static int a2w(const char* s, int n, WCHAR* out, int cap) {
    int k = 0;
    if (n < 0) n = (int)pxw_strlen(s);
    for (int i = 0; i < n && k < cap; i++) out[k++] = (uint8_t)s[i];
    return k;
}

EXPORT BOOL TextOutW(HDC h, int x, int y, const WCHAR* s, int n) { return s && n >= 0 ? text_out(DC(h), x, y, s, n, NULL) : FALSE; }
EXPORT BOOL TextOutA(HDC h, int x, int y, const char* s, int n) {
    WCHAR w[512];
    if (!s) return FALSE;
    int k = a2w(s, n, w, 512);
    return text_out(DC(h), x, y, w, k, NULL);
}
EXPORT BOOL ExtTextOutW(HDC h, int x, int y, UINT o, const RECT* r, const WCHAR* s, UINT n, const INT* dx) {
    (void)dx;
    dc_t* d = DC(h);
    if (!d) return FALSE;
    if (r && (o & 4)) {                                   // ETO_CLIPPED
        SaveDC(h);
        IntersectClipRect(h, r->left, r->top, r->right, r->bottom);
    }
    BOOL ok = text_out(d, x, y, s ? s : (const WCHAR*)L"", s ? (int)n : 0, (o & 2) ? r : NULL);   // ETO_OPAQUE
    if (r && (o & 4)) RestoreDC(h, -1);
    return ok;
}
EXPORT BOOL ExtTextOutA(HDC h, int x, int y, UINT o, const RECT* r, const char* s, UINT n, const INT* dx) {
    WCHAR w[512];
    int k = s ? a2w(s, (int)n, w, 512) : 0;
    return ExtTextOutW(h, x, y, o, r, w, (UINT)k, dx);
}
EXPORT BOOL PolyTextOutW(HDC h, const void* t, int n) { (void)h; (void)t; (void)n; return TRUE; }

EXPORT BOOL GetTextExtentPoint32W(HDC h, const WCHAR* s, int n, SIZE* sz) {
    (void)s;
    dc_t* d = DC(h);
    if (!d || !sz) return FALSE;
    sz->cx = n * cell_w(d);
    sz->cy = cell_h(d);
    return TRUE;
}
EXPORT BOOL GetTextExtentPoint32A(HDC h, const char* s, int n, SIZE* sz) { (void)s; return GetTextExtentPoint32W(h, NULL, n, sz); }
EXPORT BOOL GetTextExtentPointW(HDC h, const WCHAR* s, int n, SIZE* sz) { return GetTextExtentPoint32W(h, s, n, sz); }
EXPORT BOOL GetTextExtentPointA(HDC h, const char* s, int n, SIZE* sz) { return GetTextExtentPoint32A(h, s, n, sz); }
EXPORT BOOL GetTextExtentExPointW(HDC h, const WCHAR* s, int n, int max, INT* fit, INT* dx, SIZE* sz) {
    dc_t* d = DC(h);
    if (!d) return FALSE;
    int cw = cell_w(d);
    if (fit) *fit = max >= 0 ? (max / cw < n ? max / cw : n) : n;
    if (dx) for (int i = 0; i < n; i++) dx[i] = (i + 1) * cw;
    return GetTextExtentPoint32W(h, s, n, sz);
}
EXPORT BOOL GetCharWidth32W(HDC h, UINT a, UINT b, INT* w) { dc_t* d = DC(h); if (!d || !w) return FALSE; for (UINT i = a; i <= b; i++) w[i - a] = cell_w(d); return TRUE; }
EXPORT BOOL GetCharWidth32A(HDC h, UINT a, UINT b, INT* w) { return GetCharWidth32W(h, a, b, w); }
EXPORT BOOL GetCharWidthW(HDC h, UINT a, UINT b, INT* w) { return GetCharWidth32W(h, a, b, w); }
EXPORT BOOL GetCharWidthA(HDC h, UINT a, UINT b, INT* w) { return GetCharWidth32W(h, a, b, w); }

typedef struct {
    LONG tmHeight, tmAscent, tmDescent, tmInternalLeading, tmExternalLeading, tmAveCharWidth, tmMaxCharWidth,
         tmWeight, tmOverhang, tmDigitizedAspectX, tmDigitizedAspectY;
} tm_head_t;
static void metrics(dc_t* d, tm_head_t* t) {
    pxw_memset(t, 0, sizeof *t);
    int s = d && d->font ? d->font->scale : 1;
    t->tmHeight = 16 * s; t->tmAscent = 13 * s; t->tmDescent = 3 * s;
    t->tmAveCharWidth = t->tmMaxCharWidth = 8 * s;
    t->tmWeight = d && d->font ? d->font->weight : 400;
    t->tmDigitizedAspectX = t->tmDigitizedAspectY = 96;
}
EXPORT BOOL GetTextMetricsW(HDC h, void* out) {
    dc_t* d = DC(h);
    if (!d || !out) return FALSE;
    uint8_t* o = (uint8_t*)out;
    pxw_memset(o, 0, 60);
    metrics(d, (tm_head_t*)o);
    WCHAR* c = (WCHAR*)(o + sizeof(tm_head_t));
    c[0] = 32; c[1] = 126; c[2] = '?'; c[3] = 32;         // first, last, default, break
    o[sizeof(tm_head_t) + 8 + 3] = 0x30;                  // tmPitchAndFamily: fixed pitch bit clear, modern
    return TRUE;
}
EXPORT BOOL GetTextMetricsA(HDC h, void* out) {
    dc_t* d = DC(h);
    if (!d || !out) return FALSE;
    uint8_t* o = (uint8_t*)out;
    pxw_memset(o, 0, 56);
    metrics(d, (tm_head_t*)o);
    o[sizeof(tm_head_t)] = 32; o[sizeof(tm_head_t) + 1] = 126; o[sizeof(tm_head_t) + 2] = '?'; o[sizeof(tm_head_t) + 3] = 32;
    o[sizeof(tm_head_t) + 7] = 0x30;
    return TRUE;
}
EXPORT int GetTextFaceW(HDC h, int n, WCHAR* out) {
    static const WCHAR f[] = { 'P','r','o','x','i','m','a',' ','F','i','x','e','d',0 };
    (void)h;
    if (!out) return 14;
    int k = 0;
    for (; k < n - 1 && f[k]; k++) out[k] = f[k];
    if (n > 0) out[k] = 0;
    return k;
}
EXPORT int GetTextFaceA(HDC h, int n, char* out) {
    WCHAR w[32];
    int k = GetTextFaceW(h, 32, w);
    if (!out) return k + 1;
    int i = 0;
    for (; i < n - 1 && i < k; i++) out[i] = (char)w[i];
    if (n > 0) out[i] = 0;
    return i;
}
typedef int (__stdcall *fontenum_t)(const void*, const void*, DWORD, LPARAM);
EXPORT int EnumFontFamiliesExW(HDC h, void* lf, fontenum_t fn, LPARAM l, DWORD f) { (void)h; (void)lf; (void)fn; (void)l; (void)f; return 1; }
EXPORT int EnumFontFamiliesExA(HDC h, void* lf, fontenum_t fn, LPARAM l, DWORD f) { (void)h; (void)lf; (void)fn; (void)l; (void)f; return 1; }
EXPORT int AddFontResourceExW(const WCHAR* n, DWORD f, void* r) { (void)n; (void)f; (void)r; return 0; }
EXPORT HANDLE AddFontMemResourceEx(void* p, DWORD n, void* r, DWORD* c) { (void)p; (void)n; (void)r; if (c) *c = 1; return (HANDLE)1; }
EXPORT BOOL RemoveFontMemResourceEx(HANDLE h) { (void)h; return TRUE; }

// DrawText (USER32 calls it): lines, centred or right-aligned, one line or wrapped at words
EXPORT int PxDrawTextW(HDC h, const WCHAR* s, int n, RECT* r, UINT fmt) {
    dc_t* d = DC(h);
    if (!d || !s || !r) return 0;
    if (n < 0) n = (int)pxw_wcslen(s);
    int cw = cell_w(d), chh = cell_h(d);
    int width = r->right - r->left, cols = width > 0 ? width / cw : 1;
    if (cols < 1) cols = 1;
    int lines = 0, i = 0, maxw = 0;
    WCHAR line[512];
    while (i < n) {
        int k = 0, last_space = -1;
        while (i < n && s[i] != '\n' && k < 511) {
            if (s[i] == '\r') { i++; continue; }
            if ((fmt & 0x10) && k >= cols) {          // DT_WORDBREAK
                if (last_space > 0) { i -= k - last_space; k = last_space; }
                break;
            }
            if (s[i] == ' ') last_space = k;
            line[k++] = (fmt & 0x800) == 0 && s[i] == '&' && i + 1 < n && s[i+1] != '&' ? s[++i] : s[i];   // DT_NOPREFIX
            i++;
        }
        if (i < n && s[i] == '\n') i++;
        while (i < n && (fmt & 0x10) && s[i] == ' ' && k >= cols) i++;
        int y = r->top + lines * chh;
        if (fmt & 0x20) {                              // DT_SINGLELINE
            if (fmt & 0x4) y = (r->top + r->bottom - chh) / 2;      // DT_VCENTER
            else if (fmt & 0x8) y = r->bottom - chh;                // DT_BOTTOM
        }
        int x = r->left;
        if (fmt & 1) x = (r->left + r->right - k * cw) / 2;         // DT_CENTER
        else if (fmt & 2) x = r->right - k * cw;                    // DT_RIGHT
        if (!(fmt & 0x400)) {                                       // not DT_CALCRECT
            SaveDC(h);
            if (!(fmt & 0x100)) IntersectClipRect(h, r->left, r->top, r->right, r->bottom);   // DT_NOCLIP
            text_out(d, x, y, line, k, NULL);
            RestoreDC(h, -1);
        }
        if (k * cw > maxw) maxw = k * cw;
        lines++;
        if (fmt & 0x20) break;
    }
    if (!lines) lines = 1;
    if (fmt & 0x400) { r->right = r->left + maxw; r->bottom = r->top + lines * chh; }
    return lines * chh;
}

EXPORT COLORREF PxSysColor(int i) {
    switch (i) {
    case 1: return RGB_(0, 0, 0);          // COLOR_BACKGROUND
    case 4: case 15: return RGB_(240, 240, 240);   // COLOR_MENU, COLOR_BTNFACE
    case 5: return RGB_(255, 255, 255);    // COLOR_WINDOW
    case 6: return RGB_(100, 100, 100);    // COLOR_WINDOWFRAME
    case 7: case 8: case 18: return RGB_(0, 0, 0);  // MENUTEXT, WINDOWTEXT, BTNTEXT
    case 13: return RGB_(0, 120, 215);     // COLOR_HIGHLIGHT
    case 14: return RGB_(255, 255, 255);   // COLOR_HIGHLIGHTTEXT
    case 16: return RGB_(160, 160, 160);   // COLOR_BTNSHADOW
    case 17: return RGB_(109, 109, 109);   // COLOR_GRAYTEXT
    case 20: return RGB_(255, 255, 255);   // COLOR_BTNHIGHLIGHT
    }
    return RGB_(240, 240, 240);
}

// --- Palettes (32-bit pictures need none) -----------------------------------------------------

EXPORT HPALETTE CreatePalette(const void* lp) { (void)lp; stock_init(); return &st_pal; }
EXPORT HPALETTE SelectPalette(HDC h, HPALETTE p, BOOL bg) { (void)h; (void)p; (void)bg; stock_init(); return &st_pal; }
EXPORT UINT RealizePalette(HDC h) { (void)h; return 0; }
EXPORT UINT GetSystemPaletteEntries(HDC h, UINT s, UINT n, void* e) { (void)h; (void)s; (void)e; return n; }
EXPORT UINT GetPaletteEntries(HPALETTE p, UINT s, UINT n, void* e) { (void)p; (void)s; (void)e; return n; }
EXPORT UINT SetPaletteEntries(HPALETTE p, UINT s, UINT n, const void* e) { (void)p; (void)s; (void)e; return n; }
EXPORT BOOL AnimatePalette(HPALETTE p, UINT s, UINT n, const void* e) { (void)p; (void)s; (void)n; (void)e; return TRUE; }
EXPORT UINT GetNearestPaletteIndex(HPALETTE p, COLORREF c) { (void)p; (void)c; return 0; }
EXPORT COLORREF GetNearestColor(HDC h, COLORREF c) { (void)h; return c; }
EXPORT BOOL UnrealizeObject(HGDIOBJ o) { (void)o; return TRUE; }

// --- OpenGL's pixel formats: one 32-bit double-buffered format, no drawing yet -----------------
typedef struct { WORD size, ver; DWORD flags; BYTE type, color; BYTE pad[14]; BYTE depth, stencil; BYTE pad2[12]; } pfd_t;
EXPORT int ChoosePixelFormat(HDC h, const void* pfd) { (void)h; (void)pfd; return 1; }
EXPORT BOOL SetPixelFormat(HDC h, int f, const void* pfd) { (void)h; (void)pfd; return f == 1; }
EXPORT int GetPixelFormat(HDC h) { (void)h; return 1; }
EXPORT int DescribePixelFormat(HDC h, int f, UINT n, void* out) {
    (void)h; (void)f;
    if (out && n >= 40) {
        pfd_t* p = (pfd_t*)out;
        pxw_memset(p, 0, 40);
        p->size = 40; p->ver = 1;
        p->flags = 0x4 | 0x20 | 0x1;         // DRAW_TO_WINDOW | SUPPORT_OPENGL | DOUBLEBUFFER
        p->color = 32; p->depth = 24; p->stencil = 8;
    }
    return 1;
}
EXPORT BOOL SwapBuffers(HDC h) { (void)h; return TRUE; }

int __stdcall DllMain(void* h, DWORD reason, void* r) { (void)h; (void)reason; (void)r; return 1; }
