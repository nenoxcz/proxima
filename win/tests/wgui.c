// Stage 73 (Window Hop): a Windows program with a window, built with mingw-w64.
// It checks GDI's drawing by reading pixels back, then runs a small game loop
// (PeekMessage, a DIB drawn with StretchDIBits, a DIB section blitted with
// BitBlt) and reports the keys, characters and clicks it gets.
//   run wgui.exe          runs until the window is closed (Alt+F4 or its close button)
//   run "wgui.exe 90"     ends by itself after 90 frames (tests without a person)
// Prints "WGUI done, failures N of M"; the exit code is N.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static int fails, checks;
static void check(int ok, const char* what) {
    checks++;
    if (!ok) { fails++; printf("WGUI FAIL %s\n", what); }
}

#define GW 160
#define GH 120
static uint32_t game[GW * GH];
static HBITMAP sect;
static uint32_t* sect_bits;
static HDC mem;
static int frames, keys_down, chars, clicks, quit_after;
static char typed[64];
static int ntyped;

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE: printf("WGUI WM_CREATE\n"); return 0;
    case WM_SIZE: printf("WGUI WM_SIZE %d x %d\n", LOWORD(lp), HIWORD(lp)); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
        EndPaint(h, &ps);
        return 0;
    }
    case WM_KEYDOWN:
        keys_down++;
        printf("WGUI key down vk=%02X scan=%02X%s\n", (unsigned)wp, (unsigned)((lp >> 16) & 0xFF), (lp & (1 << 24)) ? " ext" : "");
        return 0;
    case WM_KEYUP:
        printf("WGUI key up vk=%02X\n", (unsigned)wp);
        return 0;
    case WM_CHAR:
        chars++;
        if (ntyped < 63 && wp >= 32 && wp < 127) typed[ntyped++] = (char)wp;
        printf("WGUI char '%c'\n", wp >= 32 && wp < 127 ? (char)wp : '?');
        return 0;
    case WM_LBUTTONDOWN:
        clicks++;
        printf("WGUI click %d %d\n", (short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_MOUSEMOVE: return 0;
    case WM_SETFOCUS: printf("WGUI focus\n"); return 0;
    case WM_CLOSE: printf("WGUI WM_CLOSE\n"); DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

// GDI on a memory DC, read back
static void gdi_checks(void) {
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateCompatibleBitmap(dc, 64, 32);
    check(dc && bm, "memory DC and bitmap");
    HGDIOBJ old = SelectObject(dc, bm);
    RECT r = { 0, 0, 64, 32 };
    HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
    FillRect(dc, &r, red);
    check(GetPixel(dc, 10, 10) == RGB(255, 0, 0), "FillRect then GetPixel");
    SetPixel(dc, 3, 4, RGB(1, 2, 3));
    check(GetPixel(dc, 3, 4) == RGB(1, 2, 3), "SetPixel");
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(0, 255, 0));
    SelectObject(dc, pen);
    MoveToEx(dc, 0, 20, NULL);
    LineTo(dc, 40, 20);
    check(GetPixel(dc, 30, 20) == RGB(0, 255, 0) && GetPixel(dc, 40, 20) == RGB(255, 0, 0), "LineTo leaves its last point");
    SetTextColor(dc, RGB(255, 255, 255));
    SetBkMode(dc, TRANSPARENT);
    TextOutA(dc, 0, 0, "W", 1);
    int white = 0;
    for (int y = 0; y < 16; y++) for (int x = 0; x < 8; x++) if (GetPixel(dc, x, y) == RGB(255, 255, 255)) white++;
    check(white > 10, "TextOut draws a letter");
    SIZE s;
    GetTextExtentPoint32A(dc, "abc", 3, &s);
    check(s.cx == 24 && s.cy == 16, "text size");
    // a DIB section, drawn into by hand and blitted
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 16;
    bi.bmiHeader.biHeight = -16;      // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    uint32_t* bits = NULL;
    HBITMAP ds = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&bits, NULL, 0);
    check(ds && bits, "CreateDIBSection");
    for (int i = 0; i < 256; i++) bits[i] = 0x000000FF;        // blue
    HDC dc2 = CreateCompatibleDC(NULL);
    SelectObject(dc2, ds);
    BitBlt(dc, 48, 0, 16, 16, dc2, 0, 0, SRCCOPY);
    check(GetPixel(dc, 50, 5) == RGB(0, 0, 255), "BitBlt from a DIB section");
    // a bottom-up 8-bit DIB with its colour table, stretched 2x
    struct { BITMAPINFOHEADER h; RGBQUAD c[2]; } bi8 = { { sizeof(BITMAPINFOHEADER), 4, 2, 1, 8, BI_RGB, 0, 0, 0, 2, 0 }, { { 0, 0, 0, 0 }, { 0, 200, 0, 0 } } };
    uint8_t px8[2][4] = { { 0, 0, 0, 0 }, { 1, 1, 1, 1 } };   // bottom row black, top row green
    StretchDIBits(dc, 0, 24, 8, 4, 0, 0, 4, 2, px8, (BITMAPINFO*)&bi8, DIB_RGB_COLORS, SRCCOPY);
    check(GetPixel(dc, 1, 24) == RGB(0, 200, 0) && GetPixel(dc, 1, 27) == RGB(0, 0, 0), "StretchDIBits of a bottom-up 8-bit DIB");
    RECT tr = { 0, 0, 0, 0 };
    DrawTextA(dc, "hello\nworld", -1, &tr, DT_CALCRECT);
    check(tr.right == 40 && tr.bottom == 32, "DrawText DT_CALCRECT");
    SelectObject(dc, old);
    DeleteDC(dc2);
    DeleteObject(ds);
    DeleteObject(bm);
    DeleteObject(red);
    DeleteObject(pen);
    DeleteDC(dc);
}

static void draw_frame(HWND h, HDC dc) {
    // the game's own pixels: a gradient that moves
    for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) {
        uint32_t r = (uint32_t)(x * 255 / GW), g = (uint32_t)((y * 255 / GH + frames * 3) & 255), b = (uint32_t)((frames * 5) & 255);
        game[y * GW + x] = (r << 16) | (g << 8) | b;
    }
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = GW;
    bi.bmiHeader.biHeight = -GH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    RECT r;
    GetClientRect(h, &r);
    StretchDIBits(dc, 0, 0, r.right, r.bottom - 40, 0, 0, GW, GH, game, &bi, DIB_RGB_COLORS, SRCCOPY);
    // a status line, drawn into a DIB section and blitted under it
    for (int i = 0; i < 320 * 40; i++) sect_bits[i] = 0x202430;
    char line[96];
    snprintf(line, sizeof line, "frame %d  keys %d  typed \"%s\"  clicks %d", frames, keys_down, typed, clicks);
    SetTextColor(mem, RGB(230, 230, 240));
    SetBkMode(mem, TRANSPARENT);
    TextOutA(mem, 8, 12, line, (int)strlen(line));
    BitBlt(dc, 0, r.bottom - 40, 320, 40, mem, 0, 0, SRCCOPY);
}

int main(int argc, char** argv) {
    quit_after = argc > 1 ? atoi(argv[1]) : 0;
    printf("WGUI start\n");
    gdi_checks();
    check(GetSystemMetrics(SM_CXSCREEN) > 0, "GetSystemMetrics");
    WNDCLASSEXA wc = { sizeof wc };
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "PxGuiTest";
    check(RegisterClassExA(&wc) != 0, "RegisterClassEx");
    RECT want = { 0, 0, 320, 280 };
    AdjustWindowRect(&want, WS_OVERLAPPEDWINDOW, FALSE);
    HWND h = CreateWindowExA(0, "PxGuiTest", "GUI test", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             want.right - want.left, want.bottom - want.top, NULL, NULL, wc.hInstance, NULL);
    check(h != NULL, "CreateWindowEx");
    if (!h) { printf("WGUI done, failures %d of %d\n", fails, checks); return fails; }
    RECT cr;
    GetClientRect(h, &cr);
    check(cr.right == 320 && cr.bottom == 280, "client area is what was asked");
    char title[32];
    GetWindowTextA(h, title, sizeof title);
    check(!strcmp(title, "GUI test"), "GetWindowText");
    ShowWindow(h, SW_SHOW);
    UpdateWindow(h);
    HDC wdc = GetDC(h);
    check(wdc != NULL, "GetDC");
    // the window's own pixels can be read back too
    RECT pr = { 0, 0, 4, 4 };
    HBRUSH yb = CreateSolidBrush(RGB(250, 250, 0));
    FillRect(wdc, &pr, yb);
    check(GetPixel(wdc, 1, 1) == RGB(250, 250, 0), "drawing into the window");
    DeleteObject(yb);
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 320;
    bi.bmiHeader.biHeight = -40;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    sect = CreateDIBSection(wdc, &bi, DIB_RGB_COLORS, (void**)&sect_bits, NULL, 0);
    mem = CreateCompatibleDC(wdc);
    SelectObject(mem, sect);
    DWORD t0 = GetTickCount();
    MSG m;
    int running = 1;
    while (running) {
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) { running = 0; break; }
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        if (!running) break;
        draw_frame(h, wdc);
        frames++;
        if (frames == 60) printf("WGUI 60 frames in %lu ms\n", (unsigned long)(GetTickCount() - t0));
        if (quit_after && frames >= quit_after) { PostMessageA(h, WM_CLOSE, 0, 0); quit_after = 0; }
        Sleep(0);
    }
    check(!IsWindow(h), "the window is gone after WM_CLOSE");
    printf("WGUI %d frames, %d keys, %d chars (\"%s\"), %d clicks\n", frames, keys_down, chars, typed, clicks);
    printf("WGUI done, failures %d of %d\n", fails, checks);
    return fails;
}
