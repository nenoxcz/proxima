// Stage 73 (Window Hop): MSIMG32.DLL, three drawing calls that live apart from
// GDI32 on Windows; GDI32 does the drawing.
#include "pxgui.h"

EXPORT BOOL AlphaBlend(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD fn) {
    return GdiAlphaBlend(d, x, y, w, h, s, sx, sy, sw, sh, fn);
}
EXPORT BOOL TransparentBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, UINT key) {
    return GdiTransparentBlt(d, x, y, w, h, s, sx, sy, sw, sh, key);
}
// vertices: x, y, then 16-bit red, green, blue, alpha; rectangles only (GRADIENT_FILL_RECT_H / _V)
typedef struct { LONG x, y; uint16_t r, g, b, a; } vert_t;
typedef struct { ULONG a, b; } grect_t;
__declspec(dllimport) HBRUSH CreateSolidBrush(COLORREF c);
__declspec(dllimport) BOOL DeleteObject(HGDIOBJ o);
EXPORT BOOL GradientFill(HDC dc, const vert_t* v, ULONG nv, const void* mesh, ULONG n, ULONG mode) {
    if (!v || !mesh || mode > 1) return FALSE;
    const grect_t* g = (const grect_t*)mesh;
    for (ULONG i = 0; i < n; i++) {
        if (g[i].a >= nv || g[i].b >= nv) continue;
        const vert_t* a = &v[g[i].a];
        const vert_t* b = &v[g[i].b];
        int steps = mode == 0 ? (int)(b->x - a->x) : (int)(b->y - a->y);
        if (steps < 0) steps = -steps;
        if (!steps) steps = 1;
        for (int k = 0; k < steps; k++) {
            COLORREF c = RGB_((a->r + (b->r - a->r) * k / steps) >> 8, (a->g + (b->g - a->g) * k / steps) >> 8, (a->b + (b->b - a->b) * k / steps) >> 8);
            RECT r = mode == 0 ? (RECT){ a->x + k, a->y, a->x + k + 1, b->y } : (RECT){ a->x, a->y + k, b->x, a->y + k + 1 };
            HBRUSH br = CreateSolidBrush(c);
            PxFillRect(dc, &r, br);
            DeleteObject(br);
        }
    }
    return TRUE;
}
int __stdcall DllMain(void* h, DWORD reason, void* r) { (void)h; (void)reason; (void)r; return 1; }
