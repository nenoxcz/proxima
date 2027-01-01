// Stage 73 (Window Hop): what Proxima's USER32.DLL and GDI32.DLL share.
// GDI32 draws into pictures (a window's frame, a bitmap); USER32 owns the
// windows and asks GDI32 for the device contexts of their frames, so GDI32
// needs nothing from USER32.
#ifndef PXGUI_H
#define PXGUI_H
#include "pxw.h"
#include "../abi/pxwnd.h"

typedef void* HWND;
typedef void* HDC;
typedef void* HGDIOBJ;
typedef void* HBITMAP;
typedef void* HBRUSH;
typedef void* HPEN;
typedef void* HFONT;
typedef void* HRGN;
typedef void* HPALETTE;
typedef void* HICON;
typedef void* HCURSOR;
typedef void* HMENU;
typedef void* HINSTANCE;
typedef void* HMONITOR;
typedef DWORD COLORREF;
typedef uint64_t WPARAM;
typedef int64_t LPARAM;
typedef int64_t LRESULT;
typedef uint16_t ATOM;
typedef short SHORT;
typedef int INT;
typedef unsigned long ULONG;

typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { LONG x, y; } POINT;
typedef struct { LONG cx, cy; } SIZE;

typedef struct {
    DWORD biSize;
    LONG biWidth, biHeight;
    WORD biPlanes, biBitCount;
    DWORD biCompression, biSizeImage;
    LONG biXPelsPerMeter, biYPelsPerMeter;
    DWORD biClrUsed, biClrImportant;
} BITMAPINFOHEADER;
typedef struct { BYTE rgbBlue, rgbGreen, rgbRed, rgbReserved; } RGBQUAD;
typedef struct { BITMAPINFOHEADER bmiHeader; RGBQUAD bmiColors[1]; } BITMAPINFO;
#define BI_RGB 0
#define BI_BITFIELDS 3

#define RGB_(r, g, b) ((COLORREF)((r) | ((g) << 8) | ((b) << 16)))
static inline uint32_t px_of(COLORREF c) { return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }
static inline COLORREF cr_of(uint32_t p) { return ((p >> 16) & 0xFF) | (p & 0xFF00) | ((p & 0xFF) << 16); }

// GDI32's own exports for USER32
#ifdef PXW_GDI32
#define GDIAPI_ EXPORT
#else
#define GDIAPI_ __declspec(dllimport)
#endif
GDIAPI_ HDC  PxDcForFrame(uint32_t* bits, int w, int h, int stride);   // a DC on a window's frame
GDIAPI_ void PxDcRetarget(HDC dc, uint32_t* bits, int w, int h, int stride);
GDIAPI_ int  PxDcTakeDirty(HDC dc, RECT* out);                         // 1 and the changed part, once
GDIAPI_ void PxDcReset(HDC dc);                                        // back to its first brush, pen, font
GDIAPI_ int  PxFillRect(HDC dc, const RECT* r, HBRUSH b);
GDIAPI_ int  PxFrameRect(HDC dc, const RECT* r, HBRUSH b);
GDIAPI_ int  PxDrawTextW(HDC dc, const WCHAR* s, int n, RECT* r, UINT fmt);
GDIAPI_ COLORREF PxSysColor(int i);
// ordinary GDI32 calls USER32 uses
GDIAPI_ BOOL DeleteDC(HDC dc);
GDIAPI_ BOOL PatBlt(HDC dc, int x, int y, int w, int h, DWORD rop);
GDIAPI_ HBRUSH CreateSolidBrush(COLORREF c);
GDIAPI_ int SetBkMode(HDC dc, int m);
GDIAPI_ COLORREF SetTextColor(HDC dc, COLORREF c);
GDIAPI_ BOOL DeleteObject(HGDIOBJ o);
GDIAPI_ BOOL GdiAlphaBlend(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD fn);
GDIAPI_ BOOL GdiTransparentBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, UINT key);

#endif
