// Stage 73 (Window Hop): USER32.DLL, Windows' windows and messages, on Proxima.
//
// A top-level window is a window of the kernel's (abi/pxwnd.h): its client
// area is a frame the desktop shows beside its own windows, under the
// desktop's title bar. GDI32 draws into the frame through the window's DC;
// what was drawn is presented when the program goes back to its message
// loop, or at EndPaint and ReleaseDC. Keys, the pointer, the close button
// and new sizes come from the kernel as events and become the usual
// messages (WM_KEYDOWN with the scan code in lParam, WM_CHAR from
// TranslateMessage with the US layout, WM_MOUSEMOVE, WM_LBUTTONDOWN,
// WM_MOUSEWHEEL, WM_CLOSE, WM_SIZE, WM_SETFOCUS, WM_ACTIVATE).
//
// One message queue serves the whole program (most programs pump messages
// on one thread). Child windows (controls) exist and get messages but draw
// nothing yet. MessageBox shows a real window with its buttons.
#include "pxgui.h"

typedef LRESULT (*WNDPROC)(HWND, UINT, WPARAM, LPARAM);
typedef void (*TIMERPROC)(HWND, UINT, uint64_t, DWORD);

__declspec(dllimport) DWORD WaitForMultipleObjects(DWORD n, const HANDLE* h, BOOL all, DWORD ms);

// --- Messages --------------------------------------------------------------------------
#define WM_NULL 0x0000
#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_MOVE 0x0003
#define WM_SIZE 0x0005
#define WM_ACTIVATE 0x0006
#define WM_SETFOCUS 0x0007
#define WM_KILLFOCUS 0x0008
#define WM_ENABLE 0x000A
#define WM_SETTEXT 0x000C
#define WM_GETTEXT 0x000D
#define WM_GETTEXTLENGTH 0x000E
#define WM_PAINT 0x000F
#define WM_CLOSE 0x0010
#define WM_QUIT 0x0012
#define WM_ERASEBKGND 0x0014
#define WM_SHOWWINDOW 0x0018
#define WM_ACTIVATEAPP 0x001C
#define WM_SETCURSOR 0x0020
#define WM_MOUSEACTIVATE 0x0021
#define WM_GETMINMAXINFO 0x0024
#define WM_WINDOWPOSCHANGING 0x0046
#define WM_WINDOWPOSCHANGED 0x0047
#define WM_NCCREATE 0x0081
#define WM_NCDESTROY 0x0082
#define WM_NCCALCSIZE 0x0083
#define WM_NCHITTEST 0x0084
#define WM_NCPAINT 0x0085
#define WM_NCACTIVATE 0x0086
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_CHAR 0x0102
#define WM_SYSKEYDOWN 0x0104
#define WM_SYSKEYUP 0x0105
#define WM_SYSCHAR 0x0106
#define WM_COMMAND 0x0111
#define WM_SYSCOMMAND 0x0112
#define WM_TIMER 0x0113
#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_LBUTTONUP 0x0202
#define WM_LBUTTONDBLCLK 0x0203
#define WM_RBUTTONDOWN 0x0204
#define WM_RBUTTONUP 0x0205
#define WM_MBUTTONDOWN 0x0207
#define WM_MBUTTONUP 0x0208
#define WM_MOUSEWHEEL 0x020A
#define WM_ENTERSIZEMOVE 0x0231
#define WM_EXITSIZEMOVE 0x0232
#define WM_USER 0x0400

#define WS_OVERLAPPED 0x00000000L
#define WS_POPUP 0x80000000L
#define WS_CHILD 0x40000000L
#define WS_MINIMIZE 0x20000000L
#define WS_VISIBLE 0x10000000L
#define WS_DISABLED 0x08000000L
#define WS_MAXIMIZE 0x01000000L
#define WS_CAPTION 0x00C00000L
#define WS_BORDER 0x00800000L
#define WS_THICKFRAME 0x00040000L
#define WS_MAXIMIZEBOX 0x00010000L
#define CW_USEDEFAULT ((int)0x80000000)

#define NC_X 8                      // the border and title that Windows 10 adds (AdjustWindowRect)
#define NC_TOP 31
#define NC_BOTTOM 8

typedef struct {
    HWND hwnd;
    UINT message;
    WPARAM wParam;
    LPARAM lParam;
    DWORD time;
    POINT pt;
    DWORD lPrivate;
} MSG;

typedef struct {
    int used;
    WCHAR name[64];
    ATOM atom;
    UINT style;
    WNDPROC proc;
    int unicode;
    int cls_extra, wnd_extra;
    HINSTANCE inst;
    HICON icon, icon_sm;
    HCURSOR cursor;
    HBRUSH bg;
    const void* menu;
    LONG_PTR extra[8];
} cls_t;

#define WMAGIC 0x57505830u
typedef struct wnd {
    uint32_t magic;
    int dead;
    cls_t* cls;
    WNDPROC proc;
    int unicode;
    uint32_t kid;                   // the kernel's window (0: none, a child or hidden desktop)
    uint32_t* frame;
    int stride;
    HDC dc;
    DWORD style, exstyle;
    int x, y, w, h;                 // the window (screen), with the title and borders when it has them
    int cw, ch;                     // the client area
    int sx, sy;                     // the client area's top left on the screen
    struct wnd* parent;
    struct wnd* owner;
    HMENU menu;
    HINSTANCE inst;
    LONG_PTR userdata;
    LONG_PTR id;
    WCHAR title[128];
    int visible, enabled;
    int paint;                      // needs WM_PAINT
    int erase;
    RECT inval;
    int buttons;                    // pointer buttons down (kernel bits)
    int mx, my;                     // the pointer, client coordinates
    int painting;
    struct { ATOM a; WCHAR n[24]; HANDLE v; } props[8];
    uint8_t* extra;
} wnd_t;

#define QMAX 1024
static MSG q[QMAX];
static volatile uint32_t qh, qt;
static volatile int qlock;
static int quit_code, quit_posted;
static cls_t classes[64];
static wnd_t* wins[64];
static int nwins;
static wnd_t* focus;
static wnd_t* active;
static wnd_t* capture;
static uint8_t keys[256];           // 0x80 down, 0x01 toggled
static uint8_t async_hit[256];      // pressed since the last GetAsyncKeyState
static int shown_any;
static POINT cursor_pt;
static int cursor_count;

typedef struct { HWND hwnd; uint64_t id; UINT ms; uint64_t due; TIMERPROC proc; int used; } timer_t_;
static timer_t_ timers[64];

static void lock(void) { while (__atomic_exchange_n(&qlock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause"); }
static void unlock(void) { __atomic_store_n(&qlock, 0, __ATOMIC_RELEASE); }

static uint64_t now_ms(void) { return (uint64_t)q0(PX_UPTIME_MS); }
static void sleep_ms(int ms) { q1(PX_SLEEP, ms); }
static int64_t wsys(int64_t op, int64_t a, int64_t b, int64_t c) { return q4(SYS_WND, op, a, b, c); }

static void set_last_error(DWORD e) { *(DWORD*)(pxw_teb() + TEB_LAST_ERROR) = e; }

// --- Strings -------------------------------------------------------------------------------

static void a_to_w(const char* s, WCHAR* out, int cap) {
    int k = 0;
    if (s) {
        // UTF-8 (what Proxima's programs speak) into UTF-16
        const uint8_t* p = (const uint8_t*)s;
        while (*p && k < cap - 1) {
            uint32_t c = *p++;
            if (c >= 0xC0 && (*p & 0xC0) == 0x80) {
                int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
                c &= 0x3F >> more;
                while (more-- && (*p & 0xC0) == 0x80) c = (c << 6) | (*p++ & 0x3F);
            }
            if (c >= 0x10000 && k < cap - 2) { c -= 0x10000; out[k++] = (WCHAR)(0xD800 | (c >> 10)); out[k++] = (WCHAR)(0xDC00 | (c & 0x3FF)); }
            else out[k++] = (WCHAR)c;
        }
    }
    out[k] = 0;
}
static int w_to_a(const WCHAR* s, char* out, int cap) {
    int k = 0;
    for (int i = 0; s && s[i] && k < cap - 1; i++) {
        uint32_t c = s[i];
        if (c < 0x80) out[k++] = (char)c;
        else if (c < 0x800 && k < cap - 2) { out[k++] = (char)(0xC0 | (c >> 6)); out[k++] = (char)(0x80 | (c & 0x3F)); }
        else if (k < cap - 3) { out[k++] = (char)(0xE0 | (c >> 12)); out[k++] = (char)(0x80 | ((c >> 6) & 0x3F)); out[k++] = (char)(0x80 | (c & 0x3F)); }
    }
    if (cap > 0) out[k] = 0;
    return k;
}
static int w_eqi(const WCHAR* a, const WCHAR* b) {
    for (;; a++, b++) {
        WCHAR x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a, y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
static void w_copy(WCHAR* d, const WCHAR* s, int cap) { int k = 0; for (; s && s[k] && k < cap - 1; k++) d[k] = s[k]; d[k] = 0; }
#define IS_ATOM(p) ((uintptr_t)(p) < 0x10000)

// --- Windows --------------------------------------------------------------------------------

static wnd_t* W(HWND h) {
    wnd_t* w = (wnd_t*)h;
    if (!w || (uintptr_t)w < 0x10000 || w->magic != WMAGIC || w->dead) return NULL;
    return w;
}

static int has_frame(const wnd_t* w) { return !(w->style & WS_CHILD) && (w->style & WS_CAPTION) == WS_CAPTION; }

static void post(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    lock();
    if (qh - qt < QMAX) {
        MSG* x = &q[qh % QMAX];
        x->hwnd = h; x->message = m; x->wParam = wp; x->lParam = lp;
        x->time = (DWORD)now_ms(); x->pt = cursor_pt; x->lPrivate = 0;
        qh++;
    }
    unlock();
}

// TranslateMessage's characters come next, before the input that followed the key (as on Windows)
static void post_front(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    lock();
    if (qh - qt < QMAX) {
        qt--;
        MSG* x = &q[qt % QMAX];
        x->hwnd = h; x->message = m; x->wParam = wp; x->lParam = lp;
        x->time = (DWORD)now_ms(); x->pt = cursor_pt; x->lPrivate = 0;
    }
    unlock();
}

static LRESULT call(wnd_t* w, UINT m, WPARAM wp, LPARAM lp) {
    if (!w || !w->proc) return 0;
    return w->proc(w, m, wp, lp);
}

// what was drawn into the frame goes to the screen
static void present(wnd_t* w, int wait) {
    RECT r;
    if (!w || !w->kid || !w->dc || !PxDcTakeDirty(w->dc, &r)) return;
    px_wnd_present_t p = { 0, r.left, r.top, r.right - r.left, r.bottom - r.top, (uint32_t)wait };
    wsys(WND_PRESENT, w->kid, (int64_t)&p, 0);
}
static void present_all(int wait) { for (int i = 0; i < nwins; i++) if (W(wins[i])) present(wins[i], wait); }

static void invalidate(wnd_t* w, const RECT* r, int erase) {
    RECT a = r ? *r : (RECT){ 0, 0, w->cw, w->ch };
    if (!w->paint) w->inval = a;
    else {
        if (a.left < w->inval.left) w->inval.left = a.left;
        if (a.top < w->inval.top) w->inval.top = a.top;
        if (a.right > w->inval.right) w->inval.right = a.right;
        if (a.bottom > w->inval.bottom) w->inval.bottom = a.bottom;
    }
    w->paint = 1;
    if (erase) w->erase = 1;
}

static void place(wnd_t* w) {
    if (has_frame(w)) { w->x = w->sx - NC_X; w->y = w->sy - NC_TOP; w->w = w->cw + 2 * NC_X; w->h = w->ch + NC_TOP + NC_BOTTOM; }
    else { w->x = w->sx; w->y = w->sy; w->w = w->cw; w->h = w->ch; }
}

// the kernel's window gets the new client size (new frames) and the program hears of it
static void resize(wnd_t* w, int cw, int ch, int tell) {
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    if (cw > WND_MAX_W) cw = WND_MAX_W;
    if (ch > WND_MAX_H) ch = WND_MAX_H;
    if (cw == w->cw && ch == w->ch) return;
    if (w->kid) {
        px_wnd_new_t n = {0};
        n.w = (uint32_t)cw; n.h = (uint32_t)ch;
        if (wsys(WND_SET, w->kid, (int64_t)&n, WND_SET_SIZE) < 0) return;
        w->frame = (uint32_t*)n.va;
        w->stride = (int)n.stride;
        PxDcRetarget(w->dc, w->frame, cw, ch, w->stride);
    }
    w->cw = cw; w->ch = ch;
    place(w);
    invalidate(w, NULL, 1);
    if (tell) call(w, WM_SIZE, 0, (LPARAM)((uint32_t)cw | ((uint32_t)ch << 16)));
}

static void set_title(wnd_t* w) {
    if (!w->kid) return;
    px_wnd_new_t n = {0};
    w_to_a(w->title, n.title, 64);
    wsys(WND_SET, w->kid, (int64_t)&n, WND_SET_TITLE);
}

static void activate(wnd_t* w) {
    if (!w || active == w) return;
    wnd_t* was = active;
    active = w;
    if (!was) call(w, WM_ACTIVATEAPP, 1, 0);
    call(w, WM_NCACTIVATE, 1, 0);
    call(w, WM_ACTIVATE, 1, (LPARAM)was);
    if (focus != w) {
        wnd_t* f = focus;
        focus = w;
        if (f && W(f)) call(f, WM_KILLFOCUS, (WPARAM)w, 0);
        call(w, WM_SETFOCUS, (WPARAM)f, 0);
    }
}

// --- Classes -------------------------------------------------------------------------------

static LRESULT def_proc(HWND h, UINT m, WPARAM wp, LPARAM lp, int unicode);
EXPORT BOOL DestroyWindow(HWND h);
EXPORT BOOL ShowWindow(HWND h, int cmd);
EXPORT LRESULT DefWindowProcW(HWND h, UINT m, WPARAM wp, LPARAM lp) { return def_proc(h, m, wp, lp, 1); }
EXPORT LRESULT DefWindowProcA(HWND h, UINT m, WPARAM wp, LPARAM lp) { return def_proc(h, m, wp, lp, 0); }

static cls_t* find_class(const WCHAR* name, ATOM atom) {
    for (int i = 0; i < 64; i++) {
        cls_t* c = &classes[i];
        if (!c->used) continue;
        if (atom ? c->atom == atom : w_eqi(c->name, name)) return c;
    }
    // the system's control classes: windows that exist and draw nothing yet
    static const char* sys[] = { "BUTTON", "EDIT", "STATIC", "LISTBOX", "COMBOBOX", "SCROLLBAR", "MDICLIENT", "#32770", "msctls_progress32", "SysListView32", "SysTreeView32", "RichEdit20W", "RICHEDIT50W" };
    if (!atom && name) for (unsigned i = 0; i < sizeof sys / sizeof sys[0]; i++) {
        WCHAR n[32];
        a_to_w(sys[i], n, 32);
        if (w_eqi(n, name)) {
            for (int j = 0; j < 64; j++) if (!classes[j].used) {
                cls_t* c = &classes[j];
                pxw_memset(c, 0, sizeof *c);
                c->used = 1;
                w_copy(c->name, name, 64);
                c->atom = (ATOM)(0xC000 + j);
                c->proc = DefWindowProcW;
                c->unicode = 1;
                c->wnd_extra = 64;
                return c;
            }
        }
    }
    return NULL;
}

typedef struct {
    UINT cbSize, style;
    WNDPROC lpfnWndProc;
    int cbClsExtra, cbWndExtra;
    HINSTANCE hInstance;
    HICON hIcon;
    HCURSOR hCursor;
    HBRUSH hbrBackground;
    const void* lpszMenuName;
    const void* lpszClassName;
    HICON hIconSm;
} WNDCLASSEX_;

static ATOM reg(const WNDCLASSEX_* x, int unicode) {
    if (!x || !x->lpszClassName) { set_last_error(87); return 0; }
    WCHAR name[64];
    if (IS_ATOM(x->lpszClassName)) { set_last_error(87); return 0; }
    if (unicode) w_copy(name, (const WCHAR*)x->lpszClassName, 64);
    else a_to_w((const char*)x->lpszClassName, name, 64);
    for (int i = 0; i < 64; i++) if (classes[i].used && w_eqi(classes[i].name, name)) { set_last_error(1410); return 0; }   // ERROR_CLASS_ALREADY_EXISTS
    for (int i = 0; i < 64; i++) if (!classes[i].used) {
        cls_t* c = &classes[i];
        pxw_memset(c, 0, sizeof *c);
        c->used = 1;
        w_copy(c->name, name, 64);
        c->atom = (ATOM)(0xC000 + i);
        c->style = x->style;
        c->proc = x->lpfnWndProc;
        c->unicode = unicode;
        c->cls_extra = x->cbClsExtra;
        c->wnd_extra = x->cbWndExtra;
        c->inst = x->hInstance;
        c->icon = x->hIcon;
        c->icon_sm = x->hIconSm;
        c->cursor = x->hCursor;
        c->bg = x->hbrBackground;
        c->menu = x->lpszMenuName;
        return c->atom;
    }
    set_last_error(8);
    return 0;
}

EXPORT ATOM RegisterClassExW(const WNDCLASSEX_* x) { return reg(x, 1); }
EXPORT ATOM RegisterClassExA(const WNDCLASSEX_* x) { return reg(x, 0); }
typedef struct {
    UINT style; WNDPROC lpfnWndProc; int cbClsExtra, cbWndExtra; HINSTANCE hInstance; HICON hIcon;
    HCURSOR hCursor; HBRUSH hbrBackground; const void* lpszMenuName; const void* lpszClassName;
} WNDCLASS_;
static ATOM reg_plain(const WNDCLASS_* c, int unicode) {
    if (!c) return 0;
    WNDCLASSEX_ x = { sizeof x, c->style, c->lpfnWndProc, c->cbClsExtra, c->cbWndExtra, c->hInstance, c->hIcon,
                      c->hCursor, c->hbrBackground, c->lpszMenuName, c->lpszClassName, NULL };
    return reg(&x, unicode);
}
EXPORT ATOM RegisterClassW(const WNDCLASS_* c) { return reg_plain(c, 1); }
EXPORT ATOM RegisterClassA(const WNDCLASS_* c) { return reg_plain(c, 0); }

static cls_t* class_arg(const void* name, int unicode) {
    if (IS_ATOM(name)) return find_class(NULL, (ATOM)(uintptr_t)name);
    WCHAR n[64];
    if (unicode) w_copy(n, (const WCHAR*)name, 64);
    else a_to_w((const char*)name, n, 64);
    return find_class(n, 0);
}
EXPORT BOOL UnregisterClassW(const WCHAR* n, HINSTANCE h) { (void)h; cls_t* c = class_arg(n, 1); if (!c) return FALSE; c->used = 0; return TRUE; }
EXPORT BOOL UnregisterClassA(const char* n, HINSTANCE h) { (void)h; cls_t* c = class_arg(n, 0); if (!c) return FALSE; c->used = 0; return TRUE; }
static BOOL class_info(const void* name, int unicode, WNDCLASSEX_* out, int ex) {
    cls_t* c = class_arg(name, unicode);
    if (!c || !out) { set_last_error(1411); return FALSE; }
    WNDCLASSEX_ x = { sizeof x, c->style, c->proc, c->cls_extra, c->wnd_extra, c->inst, c->icon, c->cursor, c->bg, c->menu, name, c->icon_sm };
    if (ex) *out = x;
    else pxw_memcpy(out, &x.style, sizeof(WNDCLASS_));
    return TRUE;
}
EXPORT BOOL GetClassInfoExW(HINSTANCE h, const WCHAR* n, WNDCLASSEX_* o) { (void)h; return class_info(n, 1, o, 1); }
EXPORT BOOL GetClassInfoExA(HINSTANCE h, const char* n, WNDCLASSEX_* o) { (void)h; return class_info(n, 0, o, 1); }
EXPORT BOOL GetClassInfoW(HINSTANCE h, const WCHAR* n, WNDCLASSEX_* o) { (void)h; return class_info(n, 1, o, 0); }
EXPORT BOOL GetClassInfoA(HINSTANCE h, const char* n, WNDCLASSEX_* o) { (void)h; return class_info(n, 0, o, 0); }

// --- Creating and destroying -----------------------------------------------------------------

typedef struct {
    void* lpCreateParams;
    HINSTANCE hInstance;
    HMENU hMenu;
    HWND hwndParent;
    int cy, cx, y, x;
    LONG style;
    const void* lpszName;
    const void* lpszClass;
    DWORD dwExStyle;
} CREATESTRUCT_;

static HWND create(DWORD ex, const void* cname, const void* title, DWORD style, int x, int y, int w, int h,
                   HWND parent, HMENU menu, HINSTANCE inst, void* param, int unicode) {
    cls_t* c = class_arg(cname, unicode);
    if (!c) { set_last_error(1407); return NULL; }     // ERROR_CANNOT_FIND_WND_CLASS
    wnd_t* wp = (wnd_t*)PxHeapAlloc(sizeof(wnd_t), 1);
    if (!wp) return NULL;
    wnd_t* pw = W(parent);
    wp->magic = WMAGIC;
    wp->cls = c;
    wp->proc = c->proc;
    wp->unicode = c->unicode;
    wp->style = style;
    wp->exstyle = ex;
    wp->inst = inst;
    wp->enabled = !(style & WS_DISABLED);
    if (style & WS_CHILD) { wp->parent = pw; wp->id = (LONG_PTR)menu; }
    else { wp->owner = pw; wp->menu = menu; }
    if (title) {
        if (unicode) w_copy(wp->title, (const WCHAR*)title, 128);
        else a_to_w((const char*)title, wp->title, 128);
    }
    if (c->wnd_extra > 0) wp->extra = (uint8_t*)PxHeapAlloc((size_t)c->wnd_extra, 1);
    // sizes: the window's, then the client area inside it
    if (w == CW_USEDEFAULT || w <= 0) { w = 800 + (has_frame(wp) ? 2 * NC_X : 0); h = 600 + (has_frame(wp) ? NC_TOP + NC_BOTTOM : 0); }
    if (h == CW_USEDEFAULT || h <= 0) h = 600;
    if (x == CW_USEDEFAULT) { x = -1; y = -1; }
    int cw = w, ch = h;
    if (has_frame(wp)) { cw = w - 2 * NC_X; ch = h - NC_TOP - NC_BOTTOM; }
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    wp->cw = cw; wp->ch = ch;
    wp->sx = x < 0 ? 100 : x + (has_frame(wp) ? NC_X : 0);
    wp->sy = y < 0 ? 100 : y + (has_frame(wp) ? NC_TOP : 0);
    place(wp);
    if (!(style & WS_CHILD)) {
        px_wnd_new_t n = {0};
        n.x = x < 0 ? -1 : wp->sx;
        n.y = y < 0 ? -1 : wp->sy;
        n.w = (uint32_t)(cw > WND_MAX_W ? WND_MAX_W : cw);
        n.h = (uint32_t)(ch > WND_MAX_H ? WND_MAX_H : ch);
        n.nbuf = 1;
        n.flags = (has_frame(wp) ? 0 : WND_F_POPUP) | ((style & WS_THICKFRAME) ? 0 : WND_F_NOSIZE);
        w_to_a(wp->title, n.title, 64);
        int64_t id = wsys(WND_CREATE, (int64_t)&n, 0, 0);
        if (id > 0) {
            wp->kid = (uint32_t)id;
            wp->frame = (uint32_t*)n.va;
            wp->stride = (int)n.stride;
            wp->cw = (int)n.w; wp->ch = (int)n.h;
            wp->dc = PxDcForFrame(wp->frame, wp->cw, wp->ch, wp->stride);
        }
    }
    if (!wp->dc) wp->dc = PxDcForFrame(NULL, 0, 0, 0);
    if (nwins < 64) wins[nwins++] = wp;
    CREATESTRUCT_ cs = { param, inst, menu, parent, h, w, y, x, (LONG)style, title, cname, ex };
    if (!call(wp, WM_NCCREATE, 0, (LPARAM)&cs)) { DestroyWindow(wp); return NULL; }
    call(wp, WM_NCCALCSIZE, 0, 0);
    if (call(wp, WM_CREATE, 0, (LPARAM)&cs) == -1) { DestroyWindow(wp); return NULL; }
    if (wp->dead) return NULL;
    call(wp, WM_SIZE, 0, (LPARAM)((uint32_t)wp->cw | ((uint32_t)wp->ch << 16)));
    call(wp, WM_MOVE, 0, (LPARAM)((uint32_t)(uint16_t)wp->sx | ((uint32_t)(uint16_t)wp->sy << 16)));
    invalidate(wp, NULL, 1);
    if (style & WS_VISIBLE) { wp->style &= ~WS_VISIBLE; ShowWindow(wp, 1); }
    return wp;
}

EXPORT HWND CreateWindowExW(DWORD ex, const WCHAR* cn, const WCHAR* t, DWORD st, int x, int y, int w, int h,
                            HWND p, HMENU m, HINSTANCE i, void* pa) {
    return create(ex, cn, t, st, x, y, w, h, p, m, i, pa, 1);
}
EXPORT HWND CreateWindowExA(DWORD ex, const char* cn, const char* t, DWORD st, int x, int y, int w, int h,
                            HWND p, HMENU m, HINSTANCE i, void* pa) {
    return create(ex, cn, t, st, x, y, w, h, p, m, i, pa, 0);
}

EXPORT BOOL DestroyWindow(HWND h) {
    wnd_t* w = W(h);
    if (!w) return FALSE;
    for (int i = 0; i < nwins; i++) {
        wnd_t* c = wins[i];
        if (W(c) && c != w && (c->parent == w || c->owner == w)) DestroyWindow(c);
    }
    if (w->visible) call(w, WM_SHOWWINDOW, 0, 0);
    call(w, WM_DESTROY, 0, 0);
    call(w, WM_NCDESTROY, 0, 0);
    for (int i = 0; i < 64; i++) if (timers[i].used && timers[i].hwnd == w) timers[i].used = 0;
    if (w->kid) wsys(WND_DESTROY, w->kid, 0, 0);
    w->kid = 0;
    if (w->dc) DeleteDC(w->dc);
    w->dc = NULL;
    w->dead = 1;
    if (focus == w) focus = NULL;
    if (active == w) active = NULL;
    if (capture == w) capture = NULL;
    // drop its queued messages
    lock();
    for (uint32_t i = qt; i != qh; i++) if (q[i % QMAX].hwnd == w) q[i % QMAX].message = WM_NULL, q[i % QMAX].hwnd = NULL;
    unlock();
    return TRUE;
}

EXPORT BOOL ShowWindow(HWND h, int cmd) {
    wnd_t* w = W(h);
    if (!w) return FALSE;
    int was = w->visible;
    int show = cmd != 0;                // SW_HIDE
    if (show == was) {
        if (show && cmd != 7 && cmd != 4 && cmd != 8) activate(w);
        return was;
    }
    w->visible = show;
    if (show) w->style |= WS_VISIBLE; else w->style &= ~WS_VISIBLE;
    call(w, WM_SHOWWINDOW, (WPARAM)show, 0);
    if (w->kid) {
        px_wnd_new_t n = {0};
        n.flags = show ? WND_F_SHOWN : 0;
        wsys(WND_SET, w->kid, (int64_t)&n, WND_SET_SHOW);
    }
    if (show) {
        invalidate(w, NULL, 1);
        if (!(w->style & WS_CHILD) && cmd != 4 && cmd != 7 && cmd != 8) activate(w);   // not SW_SHOWNOACTIVATE / MINNOACTIVE / SHOWNA
        shown_any = 1;
    }
    return was;
}
EXPORT BOOL ShowWindowAsync(HWND h, int cmd) { return ShowWindow(h, cmd); }

// --- The queue ---------------------------------------------------------------------------------

static const uint8_t vk_plain[0x59] = {
    0, 0x1B, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0xBD, 0xBB, 0x08, 0x09,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', 0xDB, 0xDD, 0x0D, 0x11, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', 0xBA, 0xDE, 0xC0, 0x10, 0xDC, 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', 0xBC, 0xBE, 0xBF, 0x10, 0x6A, 0x12, 0x20, 0x14, 0x70, 0x71, 0x72, 0x73, 0x74,
    0x75, 0x76, 0x77, 0x78, 0x79, 0x90, 0x91, 0x67, 0x68, 0x69, 0x6D, 0x64, 0x65, 0x66, 0x6B, 0x61,
    0x62, 0x63, 0x60, 0x6E, 0, 0, 0xE2, 0x7A, 0x7B,
};
static int vk_of(uint32_t scan) {
    uint32_t s = scan & 0xFF;
    if (scan & 0x100) {
        switch (s) {
        case 0x48: return 0x26; case 0x50: return 0x28; case 0x4B: return 0x25; case 0x4D: return 0x27;
        case 0x47: return 0x24; case 0x4F: return 0x23; case 0x49: return 0x21; case 0x51: return 0x22;
        case 0x52: return 0x2D; case 0x53: return 0x2E; case 0x1D: return 0x11; case 0x38: return 0x12;
        case 0x1C: return 0x0D; case 0x35: return 0x6F; case 0x5B: return 0x5B; case 0x5C: return 0x5C;
        case 0x5D: return 0x5D; case 0x37: return 0x2C;
        }
        return 0;
    }
    return s < sizeof vk_plain ? vk_plain[s] : 0;
}
static int sided(int vk, uint32_t scan) {
    if (vk == 0x10) return (scan & 0xFF) == 0x36 ? 0xA1 : 0xA0;
    if (vk == 0x11) return (scan & 0x100) ? 0xA3 : 0xA2;
    if (vk == 0x12) return (scan & 0x100) ? 0xA5 : 0xA4;
    return 0;
}

// the character a key makes on the US layout (0: none)
static int key_char(int vk, int shift, int ctrl, int caps) {
    if (ctrl && !shift && vk >= 'A' && vk <= 'Z') return vk - 'A' + 1;
    if (vk >= 'A' && vk <= 'Z') return (shift ^ caps) ? vk : vk + 32;
    if (vk >= '0' && vk <= '9') return shift ? ")!@#$%^&*("[vk - '0'] : vk;
    if (vk >= 0x60 && vk <= 0x69) return '0' + vk - 0x60;
    switch (vk) {
    case 0x20: return ' '; case 0x0D: return '\r'; case 0x08: return 8; case 0x09: return 9; case 0x1B: return 27;
    case 0xBD: return shift ? '_' : '-'; case 0xBB: return shift ? '+' : '='; case 0xDB: return shift ? '{' : '[';
    case 0xDD: return shift ? '}' : ']'; case 0xBA: return shift ? ':' : ';'; case 0xDE: return shift ? '"' : '\'';
    case 0xC0: return shift ? '~' : '`'; case 0xDC: return shift ? '|' : '\\'; case 0xBC: return shift ? '<' : ',';
    case 0xBE: return shift ? '>' : '.'; case 0xBF: return shift ? '?' : '/'; case 0x6A: return '*';
    case 0x6D: return '-'; case 0x6B: return '+'; case 0x6E: return '.'; case 0x6F: return '/';
    }
    return 0;
}

static wnd_t* by_kid(uint32_t kid) {
    for (int i = 0; i < nwins; i++) if (W(wins[i]) && wins[i]->kid == kid) return wins[i];
    return NULL;
}

static void on_event(const px_wnd_ev_t* e) {
    wnd_t* w = by_kid(e->id);
    if (!w) return;
    switch (e->kind) {
    case WND_EV_KEY: {
        int vk = vk_of(e->scan);
        if (!vk) return;
        int side = sided(vk, e->scan);
        int was = keys[vk] & 0x80;
        if (e->down) {
            if (!was) keys[vk] ^= 1;
            keys[vk] |= 0x80;
            async_hit[vk] = 1;
            if (side) keys[side] |= 0x80;
        } else {
            keys[vk] &= ~0x80;
            if (side) keys[side] &= ~0x80;
            if (vk == 0x10) { if (!(keys[0xA0] & 0x80) && !(keys[0xA1] & 0x80)) keys[0x10] &= ~0x80; }
        }
        if (side && e->down) keys[vk] |= 0x80;
        if (vk == 0x10 && ((keys[0xA0] | keys[0xA1]) & 0x80)) keys[0x10] |= 0x80;
        int alt = (keys[0x12] & 0x80) && vk != 0x12 ? 1 : 0;
        LPARAM lp = 1 | ((LPARAM)(e->scan & 0xFF) << 16) | ((e->scan & 0x100) ? 1LL << 24 : 0) | ((LPARAM)alt << 29);
        if (!e->down) lp |= (1LL << 30) | (1LL << 31);
        else if (was) lp |= 1LL << 30;
        UINT m = (alt || vk == 0x12 || vk == 0x79) ? (e->down ? WM_SYSKEYDOWN : WM_SYSKEYUP) : (e->down ? WM_KEYDOWN : WM_KEYUP);
        post(focus && W(focus) ? focus : w, m, (WPARAM)vk, lp);
        break;
    }
    case WND_EV_CHAR:
        post(focus && W(focus) ? focus : w, WM_CHAR, e->ch, 1);
        break;
    case WND_EV_MOUSE: {
        wnd_t* t = capture && W(capture) ? capture : w;
        w->mx = e->x; w->my = e->y;
        cursor_pt = (POINT){ w->sx + e->x, w->sy + e->y };
        keys[1] = (e->buttons & 1) ? 0x80 : 0;
        keys[2] = (e->buttons & 2) ? 0x80 : 0;
        keys[4] = (e->buttons & 4) ? 0x80 : 0;
        WPARAM mk = ((e->buttons & 1) ? 1 : 0) | ((e->buttons & 2) ? 2 : 0) | ((e->buttons & 4) ? 0x10 : 0) |
                    ((keys[0x10] & 0x80) ? 4 : 0) | ((keys[0x11] & 0x80) ? 8 : 0);
        LPARAM xy = (LPARAM)((uint32_t)(uint16_t)e->x | ((uint32_t)(uint16_t)e->y << 16));
        int changed = e->buttons ^ w->buttons;
        if (changed & 1) { if (e->buttons & 1) async_hit[1] = 1; post(t, (e->buttons & 1) ? WM_LBUTTONDOWN : WM_LBUTTONUP, mk, xy); }
        if (changed & 2) { if (e->buttons & 2) async_hit[2] = 1; post(t, (e->buttons & 2) ? WM_RBUTTONDOWN : WM_RBUTTONUP, mk, xy); }
        if (changed & 4) post(t, (e->buttons & 4) ? WM_MBUTTONDOWN : WM_MBUTTONUP, mk, xy);
        if (!changed && !e->wheel) post(t, WM_MOUSEMOVE, mk, xy);
        if (e->wheel) post(t, WM_MOUSEWHEEL, mk | ((WPARAM)(uint16_t)(int16_t)(e->wheel * 120) << 16),
                           (LPARAM)((uint32_t)(uint16_t)cursor_pt.x | ((uint32_t)(uint16_t)cursor_pt.y << 16)));
        w->buttons = e->buttons;
        break;
    }
    case WND_EV_CLOSE: post(w, WM_SYSCOMMAND, 0xF060, 0); break;          // SC_CLOSE, then WM_CLOSE
    case WND_EV_SIZE: resize(w, e->x, e->y, 1); break;
    case WND_EV_MOVE:
        w->sx = e->x; w->sy = e->y;
        place(w);
        call(w, WM_MOVE, 0, (LPARAM)((uint32_t)(uint16_t)e->x | ((uint32_t)(uint16_t)e->y << 16)));
        break;
    case WND_EV_FOCUS:
        if (e->down) activate(w);
        else if (active == w) {
            active = NULL;
            call(w, WM_ACTIVATE, 0, 0);
            call(w, WM_ACTIVATEAPP, 0, 0);
            if (focus == w) { focus = NULL; call(w, WM_KILLFOCUS, 0, 0); }
            for (int i = 0; i < 256; i++) keys[i] &= 1;           // keys held down don't stay down
        }
        break;
    case WND_EV_SHOW:
        call(w, WM_SIZE, e->down ? 0 : 1, e->down ? (LPARAM)((uint32_t)w->cw | ((uint32_t)w->ch << 16)) : 0);
        if (e->down) invalidate(w, NULL, 1);
        break;
    }
}

// events from the kernel; wait: ms to wait for the first (0: none, -1 forever)
static int pump_kernel(int64_t wait) {
    px_wnd_ev_t ev[32];
    px_wnd_evbuf_t b = { (uint64_t)ev, 32, (uint32_t)wait };
    int64_t n = wsys(WND_EVENTS, 0, (int64_t)&b, 0);
    if (n <= 0) return 0;
    for (int i = 0; i < n; i++) on_event(&ev[i]);
    return (int)n;
}

static int has_kernel_window(void) { for (int i = 0; i < nwins; i++) if (W(wins[i]) && wins[i]->kid) return 1; return 0; }

static int match(const MSG* m, HWND h, UINT lo, UINT hi) {
    if (h && h != (HWND)-1 && m->hwnd != h) return 0;
    if (h == (HWND)-1 && m->hwnd) return 0;
    if (lo || hi) return m->message >= lo && m->message <= hi;
    return 1;
}

static int next_timer_ms(uint64_t now) {
    int64_t best = -1;
    for (int i = 0; i < 64; i++) if (timers[i].used) {
        int64_t d = (int64_t)timers[i].due - (int64_t)now;
        if (d < 0) d = 0;
        if (best < 0 || d < best) best = d;
    }
    return (int)best;
}

// one message, if any: posted and input first, then painting, then timers
static int take(MSG* out, HWND h, UINT lo, UINT hi, int remove) {
    lock();
    for (uint32_t i = qt; i != qh; i++) {
        MSG* m = &q[i % QMAX];
        if (m->message == WM_NULL && !m->hwnd) { if (i == qt) qt++; continue; }
        if (!match(m, h, lo, hi)) continue;
        *out = *m;
        if (remove) {
            // close the gap
            for (uint32_t j = i; j + 1 != qh; j++) q[j % QMAX] = q[(j + 1) % QMAX];
            qh--;
        }
        unlock();
        return 1;
    }
    unlock();
    if (quit_posted && (!lo && !hi)) {
        *out = (MSG){ NULL, WM_QUIT, (WPARAM)quit_code, 0, (DWORD)now_ms(), cursor_pt, 0 };
        if (remove) quit_posted = 0;
        return 1;
    }
    if (!lo || (lo <= WM_PAINT && hi >= WM_PAINT)) {
        for (int i = 0; i < nwins; i++) {
            wnd_t* w = wins[i];
            if (!W(w) || !w->paint || !w->visible || (h && h != w)) continue;
            *out = (MSG){ w, WM_PAINT, 0, 0, (DWORD)now_ms(), cursor_pt, 0 };
            return 1;           // WM_PAINT stays until BeginPaint or ValidateRect
        }
    }
    if (!lo || (lo <= WM_TIMER && hi >= WM_TIMER)) {
        uint64_t now = now_ms();
        for (int i = 0; i < 64; i++) {
            timer_t_* t = &timers[i];
            if (!t->used || now < t->due || (h && h != t->hwnd)) continue;
            *out = (MSG){ t->hwnd, WM_TIMER, (WPARAM)t->id, (LPARAM)t->proc, (DWORD)now, cursor_pt, 0 };
            if (remove) t->due = now + t->ms;
            return 1;
        }
    }
    return 0;
}

static BOOL peek(MSG* m, HWND h, UINT lo, UINT hi, UINT flags) {
    present_all(1);
    pump_kernel(0);
    MSG tmp;
    if (!m) m = &tmp;
    if (take(m, h, lo, hi, flags & 1)) return TRUE;
    if (!(flags & 2)) q0(PX_YIELD);      // PM_NOYIELD
    return FALSE;
}
EXPORT BOOL PeekMessageW(MSG* m, HWND h, UINT lo, UINT hi, UINT f) { return peek(m, h, lo, hi, f); }
EXPORT BOOL PeekMessageA(MSG* m, HWND h, UINT lo, UINT hi, UINT f) { return peek(m, h, lo, hi, f); }

static BOOL get(MSG* m, HWND h, UINT lo, UINT hi) {
    for (;;) {
        present_all(0);
        pump_kernel(0);
        if (take(m, h, lo, hi, 1)) return m->message != WM_QUIT;
        int t = next_timer_ms(now_ms());
        int wait = t < 0 ? 20 : t < 20 ? t : 20;          // posts from other threads are seen within 20 ms
        if (has_kernel_window()) pump_kernel(wait ? wait : 1);
        else sleep_ms(wait ? wait : 1);
    }
}
EXPORT BOOL GetMessageW(MSG* m, HWND h, UINT lo, UINT hi) { return get(m, h, lo, hi); }
EXPORT BOOL GetMessageA(MSG* m, HWND h, UINT lo, UINT hi) { return get(m, h, lo, hi); }
EXPORT BOOL WaitMessage(void) {
    MSG m;
    for (;;) {
        present_all(0);
        pump_kernel(0);
        if (take(&m, NULL, 0, 0, 0)) return TRUE;
        if (has_kernel_window()) pump_kernel(20); else sleep_ms(10);
    }
}
EXPORT DWORD MsgWaitForMultipleObjects(DWORD n, const HANDLE* hs, BOOL all, DWORD ms, DWORD mask) {
    (void)mask;
    uint64_t until = ms == 0xFFFFFFFF ? 0 : now_ms() + ms;
    MSG m;
    for (;;) {
        present_all(0);
        pump_kernel(0);
        if (take(&m, NULL, 0, 0, 0)) return n;           // WAIT_OBJECT_0 + n
        if (n) {
            DWORD r = WaitForMultipleObjects(n, hs, all, 0);
            if (r != 0x102) return r;                     // not WAIT_TIMEOUT
        }
        if (until && now_ms() >= until) return 0x102;
        if (has_kernel_window()) pump_kernel(n ? 5 : 10); else sleep_ms(n ? 2 : 5);
    }
}
EXPORT DWORD MsgWaitForMultipleObjectsEx(DWORD n, const HANDLE* hs, DWORD ms, DWORD mask, DWORD flags) {
    return MsgWaitForMultipleObjects(n, hs, (flags & 1) != 0, ms, mask);
}
EXPORT DWORD GetQueueStatus(UINT f) {
    (void)f;
    pump_kernel(0);
    MSG m;
    return take(&m, NULL, 0, 0, 0) ? 0x00FF00FF : 0;
}
EXPORT BOOL GetInputState(void) { return GetQueueStatus(0) != 0; }
EXPORT LONG GetMessageTime(void) { return (LONG)now_ms(); }
EXPORT DWORD GetMessagePos(void) { return (DWORD)((uint16_t)cursor_pt.x | ((uint32_t)(uint16_t)cursor_pt.y << 16)); }
EXPORT LPARAM GetMessageExtraInfo(void) { return 0; }

EXPORT BOOL TranslateMessage(const MSG* m) {
    if (!m || (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN)) return FALSE;
    int shift = (keys[0x10] & 0x80) != 0, ctrl = (keys[0x11] & 0x80) != 0, caps = keys[0x14] & 1;
    int c = key_char((int)m->wParam, shift, ctrl, caps);
    if (!c) return FALSE;
    post_front(m->hwnd, m->message == WM_SYSKEYDOWN ? WM_SYSCHAR : WM_CHAR, (WPARAM)c, m->lParam);
    return TRUE;
}
EXPORT BOOL TranslateMessageEx(const MSG* m, UINT f) { (void)f; return TranslateMessage(m); }

EXPORT LRESULT DispatchMessageW(const MSG* m) {
    if (!m) return 0;
    if (m->message == WM_TIMER && m->lParam) { ((TIMERPROC)m->lParam)(m->hwnd, WM_TIMER, m->wParam, (DWORD)now_ms()); return 0; }
    wnd_t* w = W(m->hwnd);
    if (!w) return 0;
    LRESULT r = call(w, m->message, m->wParam, m->lParam);
    if (m->message == WM_PAINT && w->paint && !w->painting) w->paint = 0;   // a WndProc that painted without BeginPaint
    return r;
}
EXPORT LRESULT DispatchMessageA(const MSG* m) { return DispatchMessageW(m); }

EXPORT void PostQuitMessage(int code) { quit_code = code; quit_posted = 1; }
EXPORT BOOL PostMessageW(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (h == (HWND)0xFFFF) h = NULL;                      // HWND_BROADCAST: ours only
    if (h && !W(h)) { set_last_error(1400); return FALSE; }
    post(h, m, wp, lp);
    return TRUE;
}
EXPORT BOOL PostMessageA(HWND h, UINT m, WPARAM wp, LPARAM lp) { return PostMessageW(h, m, wp, lp); }
EXPORT BOOL PostThreadMessageW(DWORD t, UINT m, WPARAM wp, LPARAM lp) { (void)t; post(NULL, m, wp, lp); return TRUE; }
EXPORT BOOL PostThreadMessageA(DWORD t, UINT m, WPARAM wp, LPARAM lp) { (void)t; post(NULL, m, wp, lp); return TRUE; }
EXPORT LRESULT SendMessageW(HWND h, UINT m, WPARAM wp, LPARAM lp) { wnd_t* w = W(h); return w ? call(w, m, wp, lp) : 0; }
EXPORT LRESULT SendMessageA(HWND h, UINT m, WPARAM wp, LPARAM lp) { return SendMessageW(h, m, wp, lp); }
EXPORT LRESULT SendMessageTimeoutW(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT f, UINT t, uint64_t* r) {
    (void)f; (void)t; LRESULT x = SendMessageW(h, m, wp, lp); if (r) *r = (uint64_t)x; return 1;
}
EXPORT LRESULT SendMessageTimeoutA(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT f, UINT t, uint64_t* r) { return SendMessageTimeoutW(h, m, wp, lp, f, t, r); }
EXPORT BOOL SendNotifyMessageW(HWND h, UINT m, WPARAM wp, LPARAM lp) { SendMessageW(h, m, wp, lp); return TRUE; }
EXPORT BOOL SendNotifyMessageA(HWND h, UINT m, WPARAM wp, LPARAM lp) { SendMessageW(h, m, wp, lp); return TRUE; }
EXPORT BOOL ReplyMessage(LRESULT r) { (void)r; return FALSE; }
EXPORT BOOL InSendMessage(void) { return FALSE; }
EXPORT LRESULT CallWindowProcW(WNDPROC p, HWND h, UINT m, WPARAM wp, LPARAM lp) { return p ? p(h, m, wp, lp) : 0; }
EXPORT LRESULT CallWindowProcA(WNDPROC p, HWND h, UINT m, WPARAM wp, LPARAM lp) { return p ? p(h, m, wp, lp) : 0; }
EXPORT UINT RegisterWindowMessageW(const WCHAR* n) { (void)n; static UINT next = 0xC100; return next++; }
EXPORT UINT RegisterWindowMessageA(const char* n) { (void)n; return RegisterWindowMessageW(NULL); }

EXPORT uint64_t SetTimer(HWND h, uint64_t id, UINT ms, TIMERPROC p) {
    if (ms < 10) ms = 10;
    for (int i = 0; i < 64; i++) if (timers[i].used && timers[i].hwnd == h && h && timers[i].id == id) {
        timers[i].ms = ms; timers[i].due = now_ms() + ms; timers[i].proc = p;
        return id;
    }
    for (int i = 0; i < 64; i++) if (!timers[i].used) {
        if (!h) id = 0x7000 + (uint64_t)i;
        timers[i] = (timer_t_){ h, id, ms, now_ms() + ms, p, 1 };
        return id ? id : 1;
    }
    return 0;
}
EXPORT BOOL KillTimer(HWND h, uint64_t id) {
    for (int i = 0; i < 64; i++) if (timers[i].used && timers[i].hwnd == h && timers[i].id == id) { timers[i].used = 0; return TRUE; }
    return FALSE;
}

// --- Painting ---------------------------------------------------------------------------------

typedef struct { HDC hdc; BOOL fErase; RECT rcPaint; BOOL fRestore, fIncUpdate; BYTE rgbReserved[32]; } PAINTSTRUCT;

static void erase_bg(wnd_t* w, HDC dc) {
    if (!call(w, WM_ERASEBKGND, (WPARAM)dc, 0) && w->cls && w->cls->bg) {
        RECT r = { 0, 0, w->cw, w->ch };
        PxFillRect(dc, &r, w->cls->bg);
    }
}

EXPORT HDC BeginPaint(HWND h, PAINTSTRUCT* ps) {
    wnd_t* w = W(h);
    if (!w || !ps) return NULL;
    pxw_memset(ps, 0, sizeof *ps);
    ps->hdc = w->dc;
    ps->rcPaint = w->paint ? w->inval : (RECT){ 0, 0, 0, 0 };
    PxDcReset(w->dc);
    if (w->erase) { erase_bg(w, w->dc); w->erase = 0; }
    else ps->fErase = TRUE;
    w->paint = 0;
    w->painting = 1;
    return w->dc;
}
EXPORT BOOL EndPaint(HWND h, const PAINTSTRUCT* ps) {
    (void)ps;
    wnd_t* w = W(h);
    if (!w) return FALSE;
    w->painting = 0;
    present(w, 0);
    return TRUE;
}
EXPORT HDC GetDC(HWND h) {
    wnd_t* w = W(h);
    if (!h) { static HDC screen; if (!screen) screen = PxDcForFrame(NULL, 0, 0, 0); return screen; }
    return w ? w->dc : NULL;
}
EXPORT HDC GetDCEx(HWND h, HRGN r, DWORD f) { (void)r; (void)f; return GetDC(h); }
EXPORT HDC GetWindowDC(HWND h) { return GetDC(h); }
EXPORT int ReleaseDC(HWND h, HDC dc) { (void)dc; wnd_t* w = W(h); if (w) present(w, 0); return 1; }
EXPORT HWND WindowFromDC(HDC dc) { for (int i = 0; i < nwins; i++) if (W(wins[i]) && wins[i]->dc == dc) return wins[i]; return NULL; }
EXPORT BOOL InvalidateRect(HWND h, const RECT* r, BOOL erase) {
    wnd_t* w = W(h);
    if (!h) { for (int i = 0; i < nwins; i++) if (W(wins[i])) invalidate(wins[i], NULL, erase); return TRUE; }
    if (!w) return FALSE;
    invalidate(w, r, erase);
    return TRUE;
}
EXPORT BOOL InvalidateRgn(HWND h, HRGN r, BOOL erase) { (void)r; return InvalidateRect(h, NULL, erase); }
EXPORT BOOL ValidateRect(HWND h, const RECT* r) { (void)r; wnd_t* w = W(h); if (w) w->paint = 0; return TRUE; }
EXPORT BOOL ValidateRgn(HWND h, HRGN r) { return ValidateRect(h, (const RECT*)r); }
EXPORT BOOL UpdateWindow(HWND h) {
    wnd_t* w = W(h);
    if (!w) return FALSE;
    if (w->paint && w->visible) { call(w, WM_PAINT, 0, 0); if (!w->painting) w->paint = 0; }
    present(w, 0);
    return TRUE;
}
EXPORT BOOL RedrawWindow(HWND h, const RECT* r, HRGN g, UINT f) {
    (void)g;
    wnd_t* w = W(h);
    if (!w) return FALSE;
    if (f & 1) invalidate(w, r, (f & 4) != 0);          // RDW_INVALIDATE, RDW_ERASE
    if (f & 0x100) UpdateWindow(h);                      // RDW_UPDATENOW
    return TRUE;
}
EXPORT BOOL GetUpdateRect(HWND h, RECT* r, BOOL e) {
    (void)e;
    wnd_t* w = W(h);
    if (!w || !w->paint) { if (r) *r = (RECT){ 0, 0, 0, 0 }; return FALSE; }
    if (r) *r = w->inval;
    return TRUE;
}
EXPORT int GetUpdateRgn(HWND h, HRGN r, BOOL e) { (void)r; return GetUpdateRect(h, NULL, e) ? 2 : 1; }
EXPORT BOOL LockWindowUpdate(HWND h) { (void)h; return TRUE; }
EXPORT int FillRect(HDC dc, const RECT* r, HBRUSH b) { return PxFillRect(dc, r, b); }
EXPORT int FrameRect(HDC dc, const RECT* r, HBRUSH b) { return PxFrameRect(dc, r, b); }
EXPORT BOOL InvertRect(HDC dc, const RECT* r) { return r ? PatBlt(dc, r->left, r->top, r->right - r->left, r->bottom - r->top, 0x00550009) : FALSE; }
EXPORT int DrawTextW(HDC dc, const WCHAR* s, int n, RECT* r, UINT f) { return PxDrawTextW(dc, s, n, r, f); }
EXPORT int DrawTextA(HDC dc, const char* s, int n, RECT* r, UINT f) {
    WCHAR w[1024];
    int k = 0;
    if (!s) return 0;
    if (n < 0) n = (int)pxw_strlen(s);
    for (; k < n && k < 1023; k++) w[k] = (uint8_t)s[k];
    w[k] = 0;
    return PxDrawTextW(dc, w, k, r, f);
}
EXPORT int DrawTextExW(HDC dc, WCHAR* s, int n, RECT* r, UINT f, void* p) { (void)p; return DrawTextW(dc, s, n, r, f); }
EXPORT int DrawTextExA(HDC dc, char* s, int n, RECT* r, UINT f, void* p) { (void)p; return DrawTextA(dc, s, n, r, f); }
EXPORT BOOL DrawEdge(HDC dc, RECT* r, UINT e, UINT f) { (void)e; (void)f; return r ? PxFrameRect(dc, r, (HBRUSH)(uintptr_t)17) : FALSE; }
EXPORT BOOL DrawFocusRect(HDC dc, const RECT* r) { return InvertRect(dc, r); }
EXPORT BOOL DrawIcon(HDC dc, int x, int y, HICON i) { (void)dc; (void)x; (void)y; (void)i; return TRUE; }
EXPORT BOOL DrawIconEx(HDC dc, int x, int y, HICON i, int w, int h, UINT s, HBRUSH b, UINT f) { (void)dc; (void)x; (void)y; (void)i; (void)w; (void)h; (void)s; (void)b; (void)f; return TRUE; }

// --- The default handler ----------------------------------------------------------------------

static LRESULT def_proc(HWND h, UINT m, WPARAM wp, LPARAM lp, int unicode) {
    wnd_t* w = W(h);
    if (!w) return 0;
    switch (m) {
    case WM_NCCREATE: return TRUE;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND:
        if (w->cls && w->cls->bg) { RECT r = { 0, 0, w->cw, w->ch }; PxFillRect((HDC)wp, &r, w->cls->bg); return 1; }
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == 0xF060) { SendMessageW(h, WM_CLOSE, 0, 0); return 0; }     // SC_CLOSE
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == 0x73 && (lp & (1LL << 29))) { PostMessageW(h, WM_SYSCOMMAND, 0xF060, 0); return 0; }   // Alt+F4
        return 0;
    case WM_NCHITTEST: return 1;                              // HTCLIENT
    case WM_SETCURSOR: return TRUE;
    case WM_MOUSEACTIVATE: return 1;                          // MA_ACTIVATE
    case WM_NCACTIVATE: return TRUE;
    case WM_SETTEXT:
        if (unicode) w_copy(w->title, (const WCHAR*)lp, 128); else a_to_w((const char*)lp, w->title, 128);
        set_title(w);
        return TRUE;
    case WM_GETTEXT:
        if (!lp || !wp) return 0;
        if (unicode) { w_copy((WCHAR*)lp, w->title, (int)wp); return (LRESULT)pxw_wcslen((WCHAR*)lp); }
        return w_to_a(w->title, (char*)lp, (int)wp);
    case WM_GETTEXTLENGTH: return (LRESULT)pxw_wcslen(w->title);
    case WM_GETMINMAXINFO: return 0;
    }
    return 0;
}

// --- Window facts --------------------------------------------------------------------------------

EXPORT BOOL IsWindow(HWND h) { return W(h) != NULL; }
EXPORT BOOL IsWindowVisible(HWND h) { wnd_t* w = W(h); return w && w->visible; }
EXPORT BOOL IsWindowEnabled(HWND h) { wnd_t* w = W(h); return w && w->enabled; }
EXPORT BOOL EnableWindow(HWND h, BOOL e) { wnd_t* w = W(h); if (!w) return FALSE; BOOL was = !w->enabled; w->enabled = e; return was; }
EXPORT BOOL IsIconic(HWND h) { (void)h; return FALSE; }
EXPORT BOOL IsZoomed(HWND h) { (void)h; return FALSE; }
EXPORT BOOL IsChild(HWND p, HWND c) { wnd_t* w = W(c); return w && w->parent == p; }
EXPORT BOOL IsWindowUnicode(HWND h) { wnd_t* w = W(h); return w && w->unicode; }
EXPORT HWND GetParent(HWND h) { wnd_t* w = W(h); return w ? (w->parent ? (HWND)w->parent : (HWND)w->owner) : NULL; }
EXPORT HWND SetParent(HWND h, HWND p) { wnd_t* w = W(h); if (!w) return NULL; HWND o = w->parent; w->parent = W(p); return o; }
EXPORT HWND GetAncestor(HWND h, UINT f) { (void)f; wnd_t* w = W(h); while (w && w->parent) w = w->parent; return w; }
EXPORT HWND GetDesktopWindow(void) { return (HWND)(uintptr_t)0x10010; }
EXPORT HWND GetShellWindow(void) { return GetDesktopWindow(); }
EXPORT HWND GetForegroundWindow(void) { return active; }
EXPORT BOOL SetForegroundWindow(HWND h) { wnd_t* w = W(h); if (w) activate(w); return w != NULL; }
EXPORT HWND GetActiveWindow(void) { return active; }
EXPORT HWND SetActiveWindow(HWND h) { HWND o = active; wnd_t* w = W(h); if (w) activate(w); return o; }
EXPORT HWND GetFocus(void) { return focus; }
EXPORT HWND SetFocus(HWND h) {
    HWND o = focus;
    wnd_t* w = W(h);
    if (w && focus != w) {
        wnd_t* f = focus;
        focus = w;
        if (f && W(f)) call(f, WM_KILLFOCUS, (WPARAM)w, 0);
        call(w, WM_SETFOCUS, (WPARAM)f, 0);
    }
    return o;
}
EXPORT BOOL BringWindowToTop(HWND h) { return SetForegroundWindow(h); }
EXPORT HWND GetCapture(void) { return capture; }
EXPORT HWND SetCapture(HWND h) { HWND o = capture; capture = W(h); return o; }
EXPORT BOOL ReleaseCapture(void) { capture = NULL; return TRUE; }
EXPORT HWND GetTopWindow(HWND h) { (void)h; return active; }
EXPORT HWND GetWindow(HWND h, UINT c) {
    wnd_t* w = W(h);
    if (!w) return NULL;
    if (c == 4) return w->owner;                          // GW_OWNER
    if (c == 5) {                                         // GW_CHILD
        for (int i = 0; i < nwins; i++) if (W(wins[i]) && wins[i]->parent == w) return wins[i];
        return NULL;
    }
    return NULL;
}
EXPORT HWND GetDlgItem(HWND h, int id) {
    for (int i = 0; i < nwins; i++) if (W(wins[i]) && wins[i]->parent == h && wins[i]->id == id) return wins[i];
    return NULL;
}
EXPORT int GetDlgCtrlID(HWND h) { wnd_t* w = W(h); return w ? (int)w->id : 0; }
EXPORT HWND FindWindowW(const WCHAR* c, const WCHAR* t) {
    for (int i = 0; i < nwins; i++) {
        wnd_t* w = wins[i];
        if (!W(w) || w->parent) continue;
        if (c && !IS_ATOM(c) && !w_eqi(w->cls->name, c)) continue;
        if (t && !w_eqi(w->title, t)) continue;
        return w;
    }
    return NULL;
}
EXPORT HWND FindWindowA(const char* c, const char* t) {
    WCHAR cw[64], tw[128];
    if (c && !IS_ATOM(c)) a_to_w(c, cw, 64);
    if (t) a_to_w(t, tw, 128);
    return FindWindowW(c && !IS_ATOM(c) ? cw : NULL, t ? tw : NULL);
}
EXPORT HWND FindWindowExW(HWND p, HWND a, const WCHAR* c, const WCHAR* t) { (void)p; (void)a; return FindWindowW(c, t); }
EXPORT HWND FindWindowExA(HWND p, HWND a, const char* c, const char* t) { (void)p; (void)a; return FindWindowA(c, t); }
typedef BOOL (*WNDENUMPROC)(HWND, LPARAM);
EXPORT BOOL EnumWindows(WNDENUMPROC f, LPARAM l) {
    for (int i = 0; i < nwins; i++) if (W(wins[i]) && !wins[i]->parent && !f(wins[i], l)) break;
    return TRUE;
}
EXPORT BOOL EnumChildWindows(HWND p, WNDENUMPROC f, LPARAM l) {
    for (int i = 0; i < nwins; i++) if (W(wins[i]) && wins[i]->parent == p && !f(wins[i], l)) break;
    return TRUE;
}
EXPORT BOOL EnumThreadWindows(DWORD t, WNDENUMPROC f, LPARAM l) { (void)t; return EnumWindows(f, l); }
EXPORT DWORD GetWindowThreadProcessId(HWND h, DWORD* pid) {
    (void)h;
    if (pid) *pid = *(DWORD*)(pxw_teb() + TEB_PID);
    return *(DWORD*)(pxw_teb() + TEB_TID);
}
EXPORT int GetClassNameW(HWND h, WCHAR* out, int n) {
    wnd_t* w = W(h);
    if (!w || !out || n <= 0) return 0;
    w_copy(out, w->cls->name, n);
    return (int)pxw_wcslen(out);
}
EXPORT int GetClassNameA(HWND h, char* out, int n) { wnd_t* w = W(h); return w && out ? w_to_a(w->cls->name, out, n) : 0; }

EXPORT BOOL GetClientRect(HWND h, RECT* r) {
    wnd_t* w = W(h);
    if (!r) return FALSE;
    if (!w) {
        if (h == GetDesktopWindow()) { *r = (RECT){ 0, 0, 1280, 800 }; return TRUE; }
        return FALSE;
    }
    *r = (RECT){ 0, 0, w->cw, w->ch };
    return TRUE;
}
EXPORT BOOL GetWindowRect(HWND h, RECT* r) {
    wnd_t* w = W(h);
    if (!r) return FALSE;
    if (!w) {
        if (h == GetDesktopWindow()) { *r = (RECT){ 0, 0, 1280, 800 }; return TRUE; }
        return FALSE;
    }
    if (w->parent) { *r = (RECT){ w->parent->sx + w->x, w->parent->sy + w->y, w->parent->sx + w->x + w->w, w->parent->sy + w->y + w->h }; return TRUE; }
    *r = (RECT){ w->x, w->y, w->x + w->w, w->y + w->h };
    return TRUE;
}
EXPORT BOOL ClientToScreen(HWND h, POINT* p) { wnd_t* w = W(h); if (!w || !p) return FALSE; p->x += w->sx; p->y += w->sy; return TRUE; }
EXPORT BOOL ScreenToClient(HWND h, POINT* p) { wnd_t* w = W(h); if (!w || !p) return FALSE; p->x -= w->sx; p->y -= w->sy; return TRUE; }
EXPORT int MapWindowPoints(HWND a, HWND b, POINT* p, UINT n) {
    wnd_t* A = W(a); wnd_t* B = W(b);
    int dx = (A ? A->sx : 0) - (B ? B->sx : 0), dy = (A ? A->sy : 0) - (B ? B->sy : 0);
    for (UINT i = 0; i < n; i++) { p[i].x += dx; p[i].y += dy; }
    return (int)((uint16_t)dx | ((uint32_t)(uint16_t)dy << 16));
}
static void adjust(RECT* r, DWORD style, DWORD ex) {
    (void)ex;
    if ((style & WS_CAPTION) == WS_CAPTION && !(style & WS_CHILD)) { r->left -= NC_X; r->right += NC_X; r->top -= NC_TOP; r->bottom += NC_BOTTOM; }
}
EXPORT BOOL AdjustWindowRect(RECT* r, DWORD style, BOOL menu) { (void)menu; if (!r) return FALSE; adjust(r, style, 0); return TRUE; }
EXPORT BOOL AdjustWindowRectEx(RECT* r, DWORD style, BOOL menu, DWORD ex) { (void)menu; if (!r) return FALSE; adjust(r, style, ex); return TRUE; }
EXPORT BOOL AdjustWindowRectExForDpi(RECT* r, DWORD style, BOOL menu, DWORD ex, UINT dpi) { (void)dpi; return AdjustWindowRectEx(r, style, menu, ex); }

EXPORT BOOL SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy, UINT f) {
    (void)after;
    wnd_t* w = W(h);
    if (!w) return FALSE;
    if (!(f & 2)) {                                       // not SWP_NOMOVE
        w->sx = x + (has_frame(w) ? NC_X : 0);
        w->sy = y + (has_frame(w) ? NC_TOP : 0);
        place(w);
        if (w->kid) { px_wnd_new_t n = {0}; n.x = w->sx; n.y = w->sy; wsys(WND_SET, w->kid, (int64_t)&n, WND_SET_POS); }
        call(w, WM_MOVE, 0, (LPARAM)((uint32_t)(uint16_t)w->sx | ((uint32_t)(uint16_t)w->sy << 16)));
    }
    if (!(f & 1)) {                                       // not SWP_NOSIZE
        int ncw = cx - (has_frame(w) ? 2 * NC_X : 0), nch = cy - (has_frame(w) ? NC_TOP + NC_BOTTOM : 0);
        resize(w, ncw, nch, 1);
    }
    if (f & 0x20) call(w, WM_NCCALCSIZE, 1, 0);           // SWP_FRAMECHANGED
    if (f & 0x40) ShowWindow(h, 5);                       // SWP_SHOWWINDOW
    if (f & 0x80) ShowWindow(h, 0);                       // SWP_HIDEWINDOW
    call(w, WM_WINDOWPOSCHANGED, 0, 0);
    return TRUE;
}
EXPORT BOOL MoveWindow(HWND h, int x, int y, int cx, int cy, BOOL repaint) {
    BOOL ok = SetWindowPos(h, NULL, x, y, cx, cy, 0x4);
    if (repaint) InvalidateRect(h, NULL, TRUE);
    return ok;
}
typedef struct { UINT length, flags, showCmd; POINT minpos, maxpos; RECT normal; RECT device; } WINDOWPLACEMENT_;
EXPORT BOOL GetWindowPlacement(HWND h, WINDOWPLACEMENT_* p) {
    wnd_t* w = W(h);
    if (!w || !p) return FALSE;
    p->flags = 0; p->showCmd = w->visible ? 1 : 0;
    p->normal = (RECT){ w->x, w->y, w->x + w->w, w->y + w->h };
    return TRUE;
}
EXPORT BOOL SetWindowPlacement(HWND h, const WINDOWPLACEMENT_* p) {
    if (!p) return FALSE;
    SetWindowPos(h, NULL, p->normal.left, p->normal.top, p->normal.right - p->normal.left, p->normal.bottom - p->normal.top, 0);
    return ShowWindow(h, (int)p->showCmd) || TRUE;
}

static LONG_PTR get_long(wnd_t* w, int i) {
    switch (i) {
    case -4: return (LONG_PTR)w->proc;                    // GWLP_WNDPROC
    case -6: return (LONG_PTR)w->inst;                    // GWLP_HINSTANCE
    case -8: return (LONG_PTR)GetParent(w);               // GWLP_HWNDPARENT
    case -12: return w->id;                               // GWLP_ID
    case -16: return (LONG_PTR)(LONG)w->style;            // GWL_STYLE
    case -20: return (LONG_PTR)(LONG)w->exstyle;          // GWL_EXSTYLE
    case -21: return w->userdata;                         // GWLP_USERDATA
    }
    if (i >= 0 && w->extra && i + 8 <= w->cls->wnd_extra) return *(LONG_PTR*)(w->extra + i);
    if (i >= 0 && w->extra && i + 4 <= w->cls->wnd_extra) return *(LONG*)(w->extra + i);
    set_last_error(1413);
    return 0;
}
static LONG_PTR set_long(wnd_t* w, int i, LONG_PTR v, int wide) {
    LONG_PTR o = get_long(w, i);
    switch (i) {
    case -4: w->proc = (WNDPROC)v; return o;
    case -6: w->inst = (HINSTANCE)v; return o;
    case -12: w->id = v; return o;
    case -16: {
        DWORD was = w->style;
        w->style = (DWORD)v;
        if ((was & WS_VISIBLE) != ((DWORD)v & WS_VISIBLE)) { w->style = was; ShowWindow(w, ((DWORD)v & WS_VISIBLE) ? 5 : 0); w->style = (DWORD)v; }
        return o;
    }
    case -20: w->exstyle = (DWORD)v; return o;
    case -21: w->userdata = v; return o;
    }
    if (i >= 0 && w->extra && i + (wide ? 8 : 4) <= w->cls->wnd_extra) {
        if (wide) *(LONG_PTR*)(w->extra + i) = v; else *(LONG*)(w->extra + i) = (LONG)v;
    }
    return o;
}
EXPORT LONG_PTR GetWindowLongPtrW(HWND h, int i) { wnd_t* w = W(h); return w ? get_long(w, i) : 0; }
EXPORT LONG_PTR GetWindowLongPtrA(HWND h, int i) { return GetWindowLongPtrW(h, i); }
EXPORT LONG GetWindowLongW(HWND h, int i) { return (LONG)GetWindowLongPtrW(h, i); }
EXPORT LONG GetWindowLongA(HWND h, int i) { return (LONG)GetWindowLongPtrW(h, i); }
EXPORT LONG_PTR SetWindowLongPtrW(HWND h, int i, LONG_PTR v) { wnd_t* w = W(h); return w ? set_long(w, i, v, 1) : 0; }
EXPORT LONG_PTR SetWindowLongPtrA(HWND h, int i, LONG_PTR v) { return SetWindowLongPtrW(h, i, v); }
EXPORT LONG SetWindowLongW(HWND h, int i, LONG v) { wnd_t* w = W(h); return w ? (LONG)set_long(w, i, i == -4 || i == -21 ? (LONG_PTR)v : v, 0) : 0; }
EXPORT LONG SetWindowLongA(HWND h, int i, LONG v) { return SetWindowLongW(h, i, v); }
EXPORT WORD GetWindowWord(HWND h, int i) { return (WORD)GetWindowLongPtrW(h, i); }
EXPORT uint64_t GetClassLongPtrW(HWND h, int i) {
    wnd_t* w = W(h);
    if (!w) return 0;
    switch (i) {
    case -10: return (uint64_t)w->cls->bg;                // GCLP_HBRBACKGROUND
    case -12: return (uint64_t)w->cls->cursor;            // GCLP_HCURSOR
    case -14: return (uint64_t)w->cls->icon;              // GCLP_HICON
    case -24: return (uint64_t)w->cls->proc;              // GCLP_WNDPROC
    case -26: return w->cls->style;                       // GCL_STYLE
    case -32: return w->cls->atom;                        // GCW_ATOM
    }
    return 0;
}
EXPORT uint64_t GetClassLongPtrA(HWND h, int i) { return GetClassLongPtrW(h, i); }
EXPORT DWORD GetClassLongW(HWND h, int i) { return (DWORD)GetClassLongPtrW(h, i); }
EXPORT DWORD GetClassLongA(HWND h, int i) { return (DWORD)GetClassLongPtrW(h, i); }
EXPORT uint64_t SetClassLongPtrW(HWND h, int i, LONG_PTR v) {
    wnd_t* w = W(h);
    if (!w) return 0;
    uint64_t o = GetClassLongPtrW(h, i);
    if (i == -10) w->cls->bg = (HBRUSH)v;
    else if (i == -12) w->cls->cursor = (HCURSOR)v;
    else if (i == -14) w->cls->icon = (HICON)v;
    else if (i == -26) w->cls->style = (UINT)v;
    return o;
}
EXPORT uint64_t SetClassLongPtrA(HWND h, int i, LONG_PTR v) { return SetClassLongPtrW(h, i, v); }
EXPORT DWORD SetClassLongW(HWND h, int i, LONG v) { return (DWORD)SetClassLongPtrW(h, i, v); }
EXPORT DWORD SetClassLongA(HWND h, int i, LONG v) { return (DWORD)SetClassLongPtrW(h, i, v); }

EXPORT BOOL SetWindowTextW(HWND h, const WCHAR* t) { return (BOOL)SendMessageW(h, WM_SETTEXT, 0, (LPARAM)(t ? t : (const WCHAR*)L"")); }
EXPORT BOOL SetWindowTextA(HWND h, const char* t) {
    wnd_t* w = W(h);
    if (!w) return FALSE;
    if (w->unicode) { WCHAR b[128]; a_to_w(t, b, 128); return (BOOL)SendMessageW(h, WM_SETTEXT, 0, (LPARAM)b); }
    return (BOOL)SendMessageW(h, WM_SETTEXT, 0, (LPARAM)(t ? t : ""));
}
EXPORT int GetWindowTextW(HWND h, WCHAR* out, int n) {
    wnd_t* w = W(h);
    if (!w || !out || n <= 0) return 0;
    w_copy(out, w->title, n);
    return (int)pxw_wcslen(out);
}
EXPORT int GetWindowTextA(HWND h, char* out, int n) { wnd_t* w = W(h); return w && out && n > 0 ? w_to_a(w->title, out, n) : 0; }
EXPORT int GetWindowTextLengthW(HWND h) { wnd_t* w = W(h); return w ? (int)pxw_wcslen(w->title) : 0; }
EXPORT int GetWindowTextLengthA(HWND h) { char b[512]; wnd_t* w = W(h); return w ? w_to_a(w->title, b, 512) : 0; }
EXPORT BOOL SetPropW(HWND h, const WCHAR* n, HANDLE v) {
    wnd_t* w = W(h);
    if (!w) return FALSE;
    int free_i = -1;
    for (int i = 0; i < 8; i++) {
        int same = IS_ATOM(n) ? w->props[i].a == (ATOM)(uintptr_t)n : (w->props[i].a == 0 && w->props[i].n[0] && w_eqi(w->props[i].n, n));
        if ((w->props[i].a || w->props[i].n[0]) && same) { w->props[i].v = v; return TRUE; }
        if (!w->props[i].a && !w->props[i].n[0] && free_i < 0) free_i = i;
    }
    if (free_i < 0) return FALSE;
    if (IS_ATOM(n)) w->props[free_i].a = (ATOM)(uintptr_t)n; else w_copy(w->props[free_i].n, n, 24);
    w->props[free_i].v = v;
    return TRUE;
}
static int prop_at(wnd_t* w, const WCHAR* n) {
    for (int i = 0; i < 8; i++) {
        if (IS_ATOM(n) ? w->props[i].a == (ATOM)(uintptr_t)n : (!w->props[i].a && w->props[i].n[0] && w_eqi(w->props[i].n, n))) return i;
    }
    return -1;
}
EXPORT HANDLE GetPropW(HWND h, const WCHAR* n) { wnd_t* w = W(h); int i = w ? prop_at(w, n) : -1; return i >= 0 ? w->props[i].v : NULL; }
EXPORT HANDLE RemovePropW(HWND h, const WCHAR* n) {
    wnd_t* w = W(h);
    int i = w ? prop_at(w, n) : -1;
    if (i < 0) return NULL;
    HANDLE v = w->props[i].v;
    pxw_memset(&w->props[i], 0, sizeof w->props[i]);
    return v;
}
EXPORT BOOL SetPropA(HWND h, const char* n, HANDLE v) { WCHAR b[24]; if (IS_ATOM(n)) return SetPropW(h, (const WCHAR*)n, v); a_to_w(n, b, 24); return SetPropW(h, b, v); }
EXPORT HANDLE GetPropA(HWND h, const char* n) { WCHAR b[24]; if (IS_ATOM(n)) return GetPropW(h, (const WCHAR*)n); a_to_w(n, b, 24); return GetPropW(h, b); }
EXPORT HANDLE RemovePropA(HWND h, const char* n) { WCHAR b[24]; if (IS_ATOM(n)) return RemovePropW(h, (const WCHAR*)n); a_to_w(n, b, 24); return RemovePropW(h, b); }

// --- Keys and the pointer --------------------------------------------------------------------

EXPORT SHORT GetKeyState(int vk) { return (SHORT)(((keys[vk & 255] & 0x80) ? 0x8000 : 0) | (keys[vk & 255] & 1)); }
EXPORT SHORT GetAsyncKeyState(int vk) {
    present_all(1);
    pump_kernel(0);
    int hit = async_hit[vk & 255];
    async_hit[vk & 255] = 0;
    return (SHORT)(((keys[vk & 255] & 0x80) ? 0x8000 : 0) | (hit ? 1 : 0));
}
EXPORT BOOL GetKeyboardState(BYTE* out) { if (!out) return FALSE; pxw_memcpy(out, keys, 256); return TRUE; }
EXPORT BOOL SetKeyboardState(const BYTE* in) { if (!in) return FALSE; pxw_memcpy(keys, in, 256); return TRUE; }
EXPORT UINT MapVirtualKeyW(UINT code, UINT type) {
    if (type == 0 || type == 4) {                         // VK to scan code
        for (UINT s = 1; s < sizeof vk_plain; s++) if (vk_plain[s] == code) return s;
        static const uint8_t ext[][2] = { { 0x26, 0x48 }, { 0x28, 0x50 }, { 0x25, 0x4B }, { 0x27, 0x4D }, { 0x24, 0x47 }, { 0x23, 0x4F }, { 0x21, 0x49 }, { 0x22, 0x51 }, { 0x2D, 0x52 }, { 0x2E, 0x53 } };
        for (unsigned i = 0; i < sizeof ext / 2; i++) if (ext[i][0] == code) return ext[i][1] | (type == 4 ? 0xE000 : 0);
        if (code == 0xA0) return 0x2A;
        if (code == 0xA1) return 0x36;
        if (code == 0xA2 || code == 0xA3) return 0x1D;
        if (code == 0xA4 || code == 0xA5) return 0x38;
        return 0;
    }
    if (type == 1 || type == 3) return (UINT)vk_of(code & 0xFF);      // scan code to VK
    if (type == 2) { int c = key_char((int)code, 0, 0, 0); return c >= 'a' && c <= 'z' ? (UINT)(c - 32) : (UINT)c; }
    return 0;
}
EXPORT UINT MapVirtualKeyA(UINT c, UINT t) { return MapVirtualKeyW(c, t); }
EXPORT UINT MapVirtualKeyExW(UINT c, UINT t, void* l) { (void)l; return MapVirtualKeyW(c, t); }
EXPORT UINT MapVirtualKeyExA(UINT c, UINT t, void* l) { (void)l; return MapVirtualKeyW(c, t); }
EXPORT int ToUnicode(UINT vk, UINT sc, const BYTE* st, WCHAR* out, int n, UINT f) {
    (void)sc; (void)f;
    if (!st) st = keys;
    int c = key_char((int)vk, (st[0x10] & 0x80) != 0, (st[0x11] & 0x80) != 0, st[0x14] & 1);
    if (!c || n < 1 || !out) return 0;
    out[0] = (WCHAR)c;
    return 1;
}
EXPORT int ToUnicodeEx(UINT vk, UINT sc, const BYTE* st, WCHAR* out, int n, UINT f, void* l) { (void)l; return ToUnicode(vk, sc, st, out, n, f); }
EXPORT int ToAscii(UINT vk, UINT sc, const BYTE* st, WORD* out, UINT f) { WCHAR c; int n = ToUnicode(vk, sc, st, &c, 1, f); if (n && out) *out = c; return n; }
EXPORT int ToAsciiEx(UINT vk, UINT sc, const BYTE* st, WORD* out, UINT f, void* l) { (void)l; return ToAscii(vk, sc, st, out, f); }
EXPORT SHORT VkKeyScanW(WCHAR ch) {
    for (int vk = 0; vk < 256; vk++) {
        if (key_char(vk, 0, 0, 0) == ch) return (SHORT)vk;
        if (key_char(vk, 1, 0, 0) == ch) return (SHORT)(vk | 0x100);
    }
    return -1;
}
EXPORT SHORT VkKeyScanA(char ch) { return VkKeyScanW((uint8_t)ch); }
EXPORT SHORT VkKeyScanExW(WCHAR ch, void* l) { (void)l; return VkKeyScanW(ch); }
EXPORT SHORT VkKeyScanExA(char ch, void* l) { (void)l; return VkKeyScanA(ch); }
EXPORT int GetKeyNameTextW(LONG lp, WCHAR* out, int n) {
    int vk = vk_of(((lp >> 16) & 0xFF) | ((lp & (1 << 24)) ? 0x100 : 0));
    if (!out || n < 2) return 0;
    int c = key_char(vk, 1, 0, 0);
    out[0] = (WCHAR)(c > 32 ? c : '?');
    out[1] = 0;
    return 1;
}
EXPORT int GetKeyNameTextA(LONG lp, char* out, int n) { WCHAR w[4]; int k = GetKeyNameTextW(lp, w, 4); if (k && out && n > 1) { out[0] = (char)w[0]; out[1] = 0; } return k; }
EXPORT void* GetKeyboardLayout(DWORD t) { (void)t; return (void*)(uintptr_t)0x04090409; }
EXPORT int GetKeyboardLayoutList(int n, void** out) { if (n > 0 && out) out[0] = GetKeyboardLayout(0); return 1; }
EXPORT void* LoadKeyboardLayoutW(const WCHAR* n, UINT f) { (void)n; (void)f; return GetKeyboardLayout(0); }
EXPORT void* ActivateKeyboardLayout(void* l, UINT f) { (void)l; (void)f; return GetKeyboardLayout(0); }
EXPORT int GetKeyboardType(int t) { return t == 0 ? 4 : t == 2 ? 12 : 0; }
EXPORT UINT SendInput(UINT n, void* in, int sz) { (void)n; (void)in; (void)sz; return 0; }
EXPORT void keybd_event(BYTE vk, BYTE sc, DWORD f, ULONG_PTR x) { (void)vk; (void)sc; (void)f; (void)x; }
EXPORT void mouse_event(DWORD f, DWORD x, DWORD y, DWORD d, ULONG_PTR e) { (void)f; (void)x; (void)y; (void)d; (void)e; }
EXPORT BOOL GetCursorPos(POINT* p) {
    if (!p) return FALSE;
    px_wnd_screen_t s;
    if (wsys(WND_SCREEN, (int64_t)&s, 0, 0) == 0 && s.desktop) cursor_pt = (POINT){ s.px, s.py };
    *p = cursor_pt;
    return TRUE;
}
EXPORT BOOL GetPhysicalCursorPos(POINT* p) { return GetCursorPos(p); }
EXPORT BOOL SetCursorPos(int x, int y) { cursor_pt = (POINT){ x, y }; return TRUE; }
EXPORT HCURSOR SetCursor(HCURSOR c) { static HCURSOR cur; HCURSOR o = cur; cur = c; return o; }
EXPORT HCURSOR GetCursor(void) { return SetCursor(NULL); }
EXPORT int ShowCursor(BOOL s) { cursor_count += s ? 1 : -1; return cursor_count; }
EXPORT BOOL ClipCursor(const RECT* r) { (void)r; return TRUE; }
EXPORT BOOL GetClipCursor(RECT* r) { if (r) *r = (RECT){ 0, 0, 1280, 800 }; return TRUE; }
typedef struct { DWORD cbSize, flags; HCURSOR hCursor; POINT pt; } CURSORINFO_;
EXPORT BOOL GetCursorInfo(CURSORINFO_* c) { if (!c) return FALSE; c->flags = cursor_count >= 0 ? 1 : 0; c->hCursor = NULL; GetCursorPos(&c->pt); return TRUE; }
EXPORT BOOL TrackMouseEvent(void* t) { (void)t; return TRUE; }
EXPORT UINT GetDoubleClickTime(void) { return 500; }
EXPORT BOOL SwapMouseButton(BOOL s) { (void)s; return FALSE; }
// raw input: the program asks, and gets ordinary messages (WM_INPUT comes later)
EXPORT BOOL RegisterRawInputDevices(const void* d, UINT n, UINT sz) { (void)d; (void)n; (void)sz; return TRUE; }
EXPORT UINT GetRawInputData(void* h, UINT c, void* d, UINT* sz, UINT hs) { (void)h; (void)c; (void)d; (void)hs; if (sz) *sz = 0; return 0; }
EXPORT UINT GetRawInputDeviceList(void* l, UINT* n, UINT sz) { (void)l; (void)sz; if (n) *n = 0; return 0; }
EXPORT UINT GetRegisteredRawInputDevices(void* d, UINT* n, UINT sz) { (void)d; (void)sz; if (n) *n = 0; return 0; }

// --- Cursors, icons, resources (none are drawn yet) -------------------------------------------

EXPORT HCURSOR LoadCursorW(HINSTANCE i, const WCHAR* n) { (void)i; return (HCURSOR)((uintptr_t)n | 0x10000); }
EXPORT HCURSOR LoadCursorA(HINSTANCE i, const char* n) { (void)i; return (HCURSOR)((uintptr_t)n | 0x10000); }
EXPORT HICON LoadIconW(HINSTANCE i, const WCHAR* n) { (void)i; return (HICON)((uintptr_t)n | 0x20000); }
EXPORT HICON LoadIconA(HINSTANCE i, const char* n) { (void)i; return (HICON)((uintptr_t)n | 0x20000); }
EXPORT HANDLE LoadImageW(HINSTANCE i, const WCHAR* n, UINT t, int w, int h, UINT f) { (void)i; (void)w; (void)h; (void)f; return (f & 0x10) ? NULL : (HANDLE)((uintptr_t)n | 0x30000 | t); }   // LR_LOADFROMFILE: no
EXPORT HANDLE LoadImageA(HINSTANCE i, const char* n, UINT t, int w, int h, UINT f) { return LoadImageW(i, (const WCHAR*)n, t, w, h, f); }
EXPORT HCURSOR CreateCursor(HINSTANCE i, int x, int y, int w, int h, const void* a, const void* b) { (void)i; (void)x; (void)y; (void)w; (void)h; (void)a; (void)b; return (HCURSOR)(uintptr_t)0x10001; }
EXPORT HICON CreateIconIndirect(void* i) { (void)i; return (HICON)(uintptr_t)0x20001; }
EXPORT HICON CreateIconFromResourceEx(BYTE* b, DWORD n, BOOL ic, DWORD v, int w, int h, UINT f) { (void)b; (void)n; (void)ic; (void)v; (void)w; (void)h; (void)f; return (HICON)(uintptr_t)0x20001; }
EXPORT BOOL DestroyIcon(HICON i) { (void)i; return TRUE; }
EXPORT BOOL DestroyCursor(HCURSOR c) { (void)c; return TRUE; }
EXPORT HICON CopyIcon(HICON i) { return i; }
EXPORT BOOL GetIconInfo(HICON i, void* o) { (void)i; if (o) pxw_memset(o, 0, 32); return FALSE; }
EXPORT int LoadStringW(HINSTANCE i, UINT id, WCHAR* out, int n) { (void)i; (void)id; if (out && n > 0) out[0] = 0; return 0; }
EXPORT int LoadStringA(HINSTANCE i, UINT id, char* out, int n) { (void)i; (void)id; if (out && n > 0) out[0] = 0; return 0; }
EXPORT HANDLE LoadAcceleratorsW(HINSTANCE i, const WCHAR* n) { (void)i; (void)n; return (HANDLE)(uintptr_t)0x40001; }
EXPORT HANDLE LoadAcceleratorsA(HINSTANCE i, const char* n) { (void)i; (void)n; return (HANDLE)(uintptr_t)0x40001; }
EXPORT int TranslateAcceleratorW(HWND h, HANDLE a, MSG* m) { (void)h; (void)a; (void)m; return 0; }
EXPORT int TranslateAcceleratorA(HWND h, HANDLE a, MSG* m) { (void)h; (void)a; (void)m; return 0; }
EXPORT BOOL DestroyAcceleratorTable(HANDLE a) { (void)a; return TRUE; }
EXPORT BOOL IsDialogMessageW(HWND h, MSG* m) { (void)h; (void)m; return FALSE; }
EXPORT BOOL IsDialogMessageA(HWND h, MSG* m) { (void)h; (void)m; return FALSE; }

// Menus: there to be made and set, not shown yet
EXPORT HMENU CreateMenu(void) { return (HMENU)PxHeapAlloc(16, 1); }
EXPORT HMENU CreatePopupMenu(void) { return CreateMenu(); }
EXPORT BOOL DestroyMenu(HMENU m) { (void)m; return TRUE; }
EXPORT BOOL AppendMenuW(HMENU m, UINT f, uint64_t id, const WCHAR* s) { (void)m; (void)f; (void)id; (void)s; return TRUE; }
EXPORT BOOL AppendMenuA(HMENU m, UINT f, uint64_t id, const char* s) { (void)m; (void)f; (void)id; (void)s; return TRUE; }
EXPORT BOOL InsertMenuItemW(HMENU m, UINT i, BOOL b, const void* x) { (void)m; (void)i; (void)b; (void)x; return TRUE; }
EXPORT BOOL SetMenu(HWND h, HMENU m) { wnd_t* w = W(h); if (w) w->menu = m; return w != NULL; }
EXPORT HMENU GetMenu(HWND h) { wnd_t* w = W(h); return w ? w->menu : NULL; }
EXPORT HMENU GetSystemMenu(HWND h, BOOL r) { (void)h; (void)r; return NULL; }
EXPORT BOOL DrawMenuBar(HWND h) { (void)h; return TRUE; }
EXPORT DWORD CheckMenuItem(HMENU m, UINT i, UINT c) { (void)m; (void)i; (void)c; return 0; }
EXPORT BOOL EnableMenuItem(HMENU m, UINT i, UINT e) { (void)m; (void)i; (void)e; return TRUE; }
EXPORT BOOL TrackPopupMenu(HMENU m, UINT f, int x, int y, int r, HWND h, const RECT* p) { (void)m; (void)f; (void)x; (void)y; (void)r; (void)h; (void)p; return FALSE; }
EXPORT BOOL TrackPopupMenuEx(HMENU m, UINT f, int x, int y, HWND h, void* p) { (void)m; (void)f; (void)x; (void)y; (void)h; (void)p; return FALSE; }
EXPORT BOOL OpenClipboard(HWND h) { (void)h; return FALSE; }
EXPORT BOOL CloseClipboard(void) { return TRUE; }
EXPORT BOOL EmptyClipboard(void) { return FALSE; }
EXPORT HANDLE GetClipboardData(UINT f) { (void)f; return NULL; }
EXPORT HANDLE SetClipboardData(UINT f, HANDLE h) { (void)f; (void)h; return NULL; }
EXPORT BOOL IsClipboardFormatAvailable(UINT f) { (void)f; return FALSE; }
EXPORT UINT RegisterClipboardFormatW(const WCHAR* n) { (void)n; return 0xC200; }
EXPORT UINT RegisterClipboardFormatA(const char* n) { (void)n; return 0xC200; }
EXPORT BOOL MessageBeep(UINT t) { (void)t; return TRUE; }
EXPORT BOOL FlashWindow(HWND h, BOOL i) { (void)h; (void)i; return TRUE; }
EXPORT BOOL FlashWindowEx(void* f) { (void)f; return TRUE; }
EXPORT BOOL SetLayeredWindowAttributes(HWND h, COLORREF k, BYTE a, DWORD f) { (void)h; (void)k; (void)a; (void)f; return TRUE; }
EXPORT BOOL UpdateLayeredWindow(HWND h, HDC d, POINT* p, SIZE* s, HDC src, POINT* sp, COLORREF k, void* b, DWORD f) { (void)h; (void)d; (void)p; (void)s; (void)src; (void)sp; (void)k; (void)b; (void)f; return TRUE; }
EXPORT BOOL AttachThreadInput(DWORD a, DWORD b, BOOL c) { (void)a; (void)b; (void)c; return TRUE; }
EXPORT BOOL AllowSetForegroundWindow(DWORD p) { (void)p; return TRUE; }
EXPORT BOOL LockSetForegroundWindow(UINT c) { (void)c; return TRUE; }
EXPORT BOOL SystemParametersInfoW(UINT a, UINT u, void* p, UINT w) {
    (void)u; (void)w;
    if (a == 0x30 && p) { *(RECT*)p = (RECT){ 0, 30, 1280, 800 }; return TRUE; }     // SPI_GETWORKAREA
    if (a == 0x2029 && p) { *(UINT*)p = 1; return TRUE; }   // SPI_GETWHEELSCROLLLINES... close enough
    if (p && u) pxw_memset(p, 0, u > 512 ? 512 : u);
    return TRUE;
}
EXPORT BOOL SystemParametersInfoA(UINT a, UINT u, void* p, UINT w) { return SystemParametersInfoW(a, u, p, w); }

EXPORT int GetSystemMetrics(int i) {
    switch (i) {
    case 0: case 78: return 1280;            // SM_CXSCREEN, SM_CXVIRTUALSCREEN
    case 1: case 79: return 800;             // SM_CYSCREEN
    case 76: case 77: return 0;              // SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN
    case 80: return 1;                       // SM_CMONITORS
    case 4: return 23;                       // SM_CYCAPTION
    case 5: case 6: return 1;                // SM_CXBORDER
    case 7: case 8: return 3;                // SM_CXFIXEDFRAME
    case 32: case 33: return 8;              // SM_CXFRAME (with padding)
    case 92: return 4;                       // SM_CXPADDEDBORDER
    case 11: case 12: return 32;             // SM_CXICON
    case 13: case 14: return 32;             // SM_CXCURSOR
    case 16: return 1280;                    // SM_CXFULLSCREEN
    case 17: return 770;
    case 19: return 1;                       // SM_MOUSEPRESENT
    case 43: return 3;                       // SM_CMOUSEBUTTONS
    case 75: return 1;                       // SM_MOUSEWHEELPRESENT
    case 49: case 50: return 16;             // SM_CXSMICON
    case 28: case 29: return 100;            // SM_CXMINTRACK
    case 59: return 1280; case 60: return 800;   // SM_CXMAXTRACK
    case 36: case 37: return 4;              // SM_CXDOUBLECLK
    case 2: case 3: case 20: case 21: return 17;   // scroll bars
    case 15: return 20;                      // SM_CYMENU
    }
    return 0;
}
EXPORT int GetSystemMetricsForDpi(int i, UINT d) { (void)d; return GetSystemMetrics(i); }
EXPORT DWORD GetSysColor(int i) { return PxSysColor(i); }
EXPORT HBRUSH GetSysColorBrush(int i) { return (HBRUSH)(uintptr_t)(i + 1); }
EXPORT BOOL SetProcessDPIAware(void) { return TRUE; }
EXPORT BOOL IsProcessDPIAware(void) { return TRUE; }
EXPORT BOOL SetProcessDpiAwarenessContext(void* c) { (void)c; return TRUE; }
EXPORT void* SetThreadDpiAwarenessContext(void* c) { (void)c; return (void*)(intptr_t)-4; }
EXPORT void* GetThreadDpiAwarenessContext(void) { return (void*)(intptr_t)-4; }
EXPORT BOOL AreDpiAwarenessContextsEqual(void* a, void* b) { return a == b; }
EXPORT UINT GetDpiForWindow(HWND h) { (void)h; return 96; }
EXPORT UINT GetDpiForSystem(void) { return 96; }
EXPORT BOOL EnableNonClientDpiScaling(HWND h) { (void)h; return TRUE; }

// One monitor, the screen
typedef struct { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; WCHAR szDevice[32]; } MONITORINFOEX_;
#define MONITOR_ONE ((HMONITOR)(uintptr_t)0x10020)
EXPORT HMONITOR MonitorFromWindow(HWND h, DWORD f) { (void)h; (void)f; return MONITOR_ONE; }
EXPORT HMONITOR MonitorFromPoint(POINT p, DWORD f) { (void)p; (void)f; return MONITOR_ONE; }
EXPORT HMONITOR MonitorFromRect(const RECT* r, DWORD f) { (void)r; (void)f; return MONITOR_ONE; }
static BOOL mon_info(HMONITOR m, MONITORINFOEX_* i, int wide) {
    (void)m;
    if (!i) return FALSE;
    i->rcMonitor = (RECT){ 0, 0, 1280, 800 };
    i->rcWork = (RECT){ 0, 30, 1280, 800 };
    i->dwFlags = 1;                          // MONITORINFOF_PRIMARY
    if (i->cbSize >= sizeof(MONITORINFOEX_) - 32) {
        static const char n[] = "\\\\.\\DISPLAY1";
        if (wide) { for (int k = 0; k < 13; k++) i->szDevice[k] = (WCHAR)n[k]; }
        else pxw_memcpy(i->szDevice, n, 13);
    }
    return TRUE;
}
EXPORT BOOL GetMonitorInfoW(HMONITOR m, MONITORINFOEX_* i) { return mon_info(m, i, 1); }
EXPORT BOOL GetMonitorInfoA(HMONITOR m, MONITORINFOEX_* i) { return mon_info(m, i, 0); }
typedef BOOL (*MONITORENUMPROC)(HMONITOR, HDC, RECT*, LPARAM);
EXPORT BOOL EnumDisplayMonitors(HDC dc, const RECT* c, MONITORENUMPROC f, LPARAM l) { (void)dc; (void)c; RECT r = { 0, 0, 1280, 800 }; if (f) f(MONITOR_ONE, NULL, &r, l); return TRUE; }
// DEVMODE: the one mode the screen has
static BOOL display_mode(DWORD n, uint8_t* dm, int wide) {
    if (!dm || (n != 0xFFFFFFFF && n != 0xFFFFFFFE && n != 0)) return FALSE;
    int name = wide ? 64 : 32;
    // dmFields, dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFrequency sit after the name
    uint8_t* p = dm + name;
    *(WORD*)(p + 4) = (WORD)(wide ? 220 : 156);           // dmSize
    *(DWORD*)(p + 8) = 0x5C0000 | 0x40000;                // fields: bpp, width, height, frequency
    *(DWORD*)(p + 104 - 32 + (wide ? 64 : 32) - name) = 32;
    uint8_t* after = dm + (wide ? 168 : 104);             // dmBitsPerPel
    *(DWORD*)after = 32;
    *(DWORD*)(after + 4) = 1280;
    *(DWORD*)(after + 8) = 800;
    *(DWORD*)(after + 16) = 60;                           // dmDisplayFrequency
    return TRUE;
}
EXPORT BOOL EnumDisplaySettingsW(const WCHAR* d, DWORD n, void* dm) { (void)d; return display_mode(n, (uint8_t*)dm, 1); }
EXPORT BOOL EnumDisplaySettingsA(const char* d, DWORD n, void* dm) { (void)d; return display_mode(n, (uint8_t*)dm, 0); }
EXPORT BOOL EnumDisplaySettingsExW(const WCHAR* d, DWORD n, void* dm, DWORD f) { (void)f; return EnumDisplaySettingsW(d, n, dm); }
EXPORT BOOL EnumDisplaySettingsExA(const char* d, DWORD n, void* dm, DWORD f) { (void)f; return EnumDisplaySettingsA(d, n, dm); }
EXPORT LONG ChangeDisplaySettingsW(void* dm, DWORD f) { (void)f; return dm ? -2 : 0; }        // DISP_CHANGE_BADMODE: the program stays windowed
EXPORT LONG ChangeDisplaySettingsA(void* dm, DWORD f) { return ChangeDisplaySettingsW(dm, f); }
EXPORT LONG ChangeDisplaySettingsExW(const WCHAR* d, void* dm, HWND h, DWORD f, void* l) { (void)d; (void)h; (void)l; return ChangeDisplaySettingsW(dm, f); }
EXPORT LONG ChangeDisplaySettingsExA(const char* d, void* dm, HWND h, DWORD f, void* l) { (void)d; (void)h; (void)l; return ChangeDisplaySettingsW(dm, f); }
EXPORT BOOL EnumDisplayDevicesW(const WCHAR* d, DWORD i, void* dd, DWORD f) {
    (void)d; (void)f;
    if (i || !dd) return FALSE;
    uint8_t* p = (uint8_t*)dd;
    DWORD cb = *(DWORD*)p;
    pxw_memset(p + 4, 0, cb > 4 ? cb - 4 : 0);
    static const char n[] = "\\\\.\\DISPLAY1", s[] = "Proxima display";
    for (int k = 0; n[k]; k++) ((WCHAR*)(p + 4))[k] = (WCHAR)n[k];
    for (int k = 0; s[k]; k++) ((WCHAR*)(p + 68))[k] = (WCHAR)s[k];
    *(DWORD*)(p + 324) = 5;                  // ATTACHED_TO_DESKTOP | PRIMARY_DEVICE
    return TRUE;
}
EXPORT BOOL EnumDisplayDevicesA(const char* d, DWORD i, void* dd, DWORD f) {
    (void)d; (void)f;
    if (i || !dd) return FALSE;
    uint8_t* p = (uint8_t*)dd;
    DWORD cb = *(DWORD*)p;
    pxw_memset(p + 4, 0, cb > 4 ? cb - 4 : 0);
    pxw_memcpy(p + 4, "\\\\.\\DISPLAY1", 13);
    pxw_memcpy(p + 36, "Proxima display", 16);
    *(DWORD*)(p + 164) = 5;
    return TRUE;
}

// --- Rectangles --------------------------------------------------------------------------------

EXPORT BOOL SetRect(RECT* r, int l, int t, int rr, int b) { if (!r) return FALSE; *r = (RECT){ l, t, rr, b }; return TRUE; }
EXPORT BOOL SetRectEmpty(RECT* r) { if (!r) return FALSE; *r = (RECT){ 0, 0, 0, 0 }; return TRUE; }
EXPORT BOOL CopyRect(RECT* d, const RECT* s) { if (!d || !s) return FALSE; *d = *s; return TRUE; }
EXPORT BOOL IsRectEmpty(const RECT* r) { return !r || r->right <= r->left || r->bottom <= r->top; }
EXPORT BOOL InflateRect(RECT* r, int x, int y) { if (!r) return FALSE; r->left -= x; r->right += x; r->top -= y; r->bottom += y; return TRUE; }
EXPORT BOOL OffsetRect(RECT* r, int x, int y) { if (!r) return FALSE; r->left += x; r->right += x; r->top += y; r->bottom += y; return TRUE; }
EXPORT BOOL PtInRect(const RECT* r, POINT p) { return r && p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom; }
EXPORT BOOL EqualRect(const RECT* a, const RECT* b) { return a && b && a->left == b->left && a->top == b->top && a->right == b->right && a->bottom == b->bottom; }
EXPORT BOOL IntersectRect(RECT* d, const RECT* a, const RECT* b) {
    if (!d || !a || !b) return FALSE;
    RECT r = { a->left > b->left ? a->left : b->left, a->top > b->top ? a->top : b->top,
               a->right < b->right ? a->right : b->right, a->bottom < b->bottom ? a->bottom : b->bottom };
    if (r.right <= r.left || r.bottom <= r.top) { *d = (RECT){ 0, 0, 0, 0 }; return FALSE; }
    *d = r;
    return TRUE;
}
EXPORT BOOL UnionRect(RECT* d, const RECT* a, const RECT* b) {
    if (!d || !a || !b) return FALSE;
    if (IsRectEmpty(a)) { *d = *b; return !IsRectEmpty(b); }
    if (IsRectEmpty(b)) { *d = *a; return TRUE; }
    *d = (RECT){ a->left < b->left ? a->left : b->left, a->top < b->top ? a->top : b->top,
                 a->right > b->right ? a->right : b->right, a->bottom > b->bottom ? a->bottom : b->bottom };
    return TRUE;
}
EXPORT BOOL SubtractRect(RECT* d, const RECT* a, const RECT* b) { (void)b; if (!d || !a) return FALSE; *d = *a; return !IsRectEmpty(d); }

// --- Characters and wsprintf -----------------------------------------------------------------

EXPORT char* CharUpperA(char* s) {
    if ((uintptr_t)s < 0x10000) { int c = (int)(uintptr_t)s; return (char*)(uintptr_t)(c >= 'a' && c <= 'z' ? c - 32 : c); }
    for (char* p = s; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    return s;
}
EXPORT char* CharLowerA(char* s) {
    if ((uintptr_t)s < 0x10000) { int c = (int)(uintptr_t)s; return (char*)(uintptr_t)(c >= 'A' && c <= 'Z' ? c + 32 : c); }
    for (char* p = s; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
    return s;
}
EXPORT WCHAR* CharUpperW(WCHAR* s) {
    if ((uintptr_t)s < 0x10000) { int c = (int)(uintptr_t)s; return (WCHAR*)(uintptr_t)(c >= 'a' && c <= 'z' ? c - 32 : c); }
    for (WCHAR* p = s; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    return s;
}
EXPORT WCHAR* CharLowerW(WCHAR* s) {
    if ((uintptr_t)s < 0x10000) { int c = (int)(uintptr_t)s; return (WCHAR*)(uintptr_t)(c >= 'A' && c <= 'Z' ? c + 32 : c); }
    for (WCHAR* p = s; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
    return s;
}
EXPORT DWORD CharUpperBuffA(char* s, DWORD n) { for (DWORD i = 0; i < n; i++) if (s[i] >= 'a' && s[i] <= 'z') s[i] -= 32; return n; }
EXPORT DWORD CharUpperBuffW(WCHAR* s, DWORD n) { for (DWORD i = 0; i < n; i++) if (s[i] >= 'a' && s[i] <= 'z') s[i] -= 32; return n; }
EXPORT DWORD CharLowerBuffW(WCHAR* s, DWORD n) { for (DWORD i = 0; i < n; i++) if (s[i] >= 'A' && s[i] <= 'Z') s[i] += 32; return n; }
EXPORT char* CharNextA(const char* s) { return (char*)(*s ? s + 1 : s); }
EXPORT WCHAR* CharNextW(const WCHAR* s) { return (WCHAR*)(*s ? s + 1 : s); }
EXPORT char* CharPrevA(const char* a, const char* s) { return (char*)(s > a ? s - 1 : a); }
EXPORT WCHAR* CharPrevW(const WCHAR* a, const WCHAR* s) { return (WCHAR*)(s > a ? s - 1 : a); }
EXPORT BOOL IsCharAlphaA(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
EXPORT BOOL IsCharAlphaW(WCHAR c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0xC0; }
EXPORT BOOL IsCharAlphaNumericA(char c) { return IsCharAlphaA(c) || (c >= '0' && c <= '9'); }
EXPORT BOOL IsCharAlphaNumericW(WCHAR c) { return IsCharAlphaW(c) || (c >= '0' && c <= '9'); }
EXPORT BOOL IsCharUpperW(WCHAR c) { return c >= 'A' && c <= 'Z'; }
EXPORT BOOL IsCharLowerW(WCHAR c) { return c >= 'a' && c <= 'z'; }

// wsprintf's own small set: %d %i %u %x %X %c %s %S %ls %hs %p, width, '-', '0', 'l', 'h', 'I64'
static int fmt(void* out, int wide, int cap, const void* f, va_list ap) {
    int k = 0;
#define PUT(c) do { if (k < cap - 1) { if (wide) ((WCHAR*)out)[k] = (WCHAR)(c); else ((char*)out)[k] = (char)(c); } k++; } while (0)
    for (int i = 0;; i++) {
        int c = wide ? ((const WCHAR*)f)[i] : (uint8_t)((const char*)f)[i];
        if (!c) break;
        if (c != '%') { PUT(c); continue; }
        c = wide ? ((const WCHAR*)f)[++i] : (uint8_t)((const char*)f)[++i];
        int left = 0, zero = 0, width = 0, l64 = 0, lng = 0, shrt = 0;
        if (c == '-') { left = 1; c = wide ? ((const WCHAR*)f)[++i] : (uint8_t)((const char*)f)[++i]; }
        if (c == '0') { zero = 1; c = wide ? ((const WCHAR*)f)[++i] : (uint8_t)((const char*)f)[++i]; }
        while (c >= '0' && c <= '9') { width = width * 10 + c - '0'; c = wide ? ((const WCHAR*)f)[++i] : (uint8_t)((const char*)f)[++i]; }
        if (c == '.') { do c = wide ? ((const WCHAR*)f)[++i] : (uint8_t)((const char*)f)[++i]; while (c >= '0' && c <= '9'); }
        if (c == 'l') { lng = 1; c = wide ? ((const WCHAR*)f)[++i] : (uint8_t)((const char*)f)[++i]; }
        else if (c == 'h') { shrt = 1; c = wide ? ((const WCHAR*)f)[++i] : (uint8_t)((const char*)f)[++i]; }
        else if (c == 'I') {
            int c2 = wide ? ((const WCHAR*)f)[i + 1] : ((const char*)f)[i + 1], c3 = wide ? ((const WCHAR*)f)[i + 2] : ((const char*)f)[i + 2];
            if (c2 == '6' && c3 == '4') { l64 = 1; i += 2; }
            c = wide ? ((const WCHAR*)f)[++i] : (uint8_t)((const char*)f)[++i];
        }
        char num[32];
        int n = 0;
        if (c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X' || c == 'p') {
            uint64_t v;
            int neg = 0;
            if (c == 'p') { v = (uint64_t)va_arg(ap, void*); width = 16; zero = 1; c = 'X'; }
            else if (l64) v = va_arg(ap, uint64_t);
            else v = (uint32_t)va_arg(ap, int);
            if ((c == 'd' || c == 'i') && !l64 && (int32_t)v < 0) { neg = 1; v = (uint64_t)(-(int64_t)(int32_t)v); }
            else if ((c == 'd' || c == 'i') && l64 && (int64_t)v < 0) { neg = 1; v = (uint64_t)(-(int64_t)v); }
            int base = c == 'x' || c == 'X' ? 16 : 10;
            const char* dg = c == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
            do { num[n++] = dg[v % base]; v /= base; } while (v);
            if (neg) num[n++] = '-';
            (void)shrt;
            int pad = width > n ? width - n : 0;
            if (!left && !zero) while (pad--) PUT(' ');
            if (!left && zero) { if (neg) { PUT('-'); n--; } while (pad--) PUT('0'); }
            while (n) PUT(num[--n]);
            if (left) while (pad-- > 0) PUT(' ');
            continue;
        }
        if (c == 'c') { int ch = va_arg(ap, int); PUT(ch); continue; }
        if (c == 's' || c == 'S') {
            int ws = wide ? (c == 's' && !shrt) || lng : (c == 'S') || lng;
            const void* s = va_arg(ap, const void*);
            if (!s) s = ws ? (const void*)L"(null)" : (const void*)"(null)";
            int len = ws ? (int)pxw_wcslen((const WCHAR*)s) : (int)pxw_strlen((const char*)s);
            int pad = width > len ? width - len : 0;
            if (!left) while (pad-- > 0) PUT(' ');
            for (int j = 0; j < len; j++) PUT(ws ? ((const WCHAR*)s)[j] : (uint8_t)((const char*)s)[j]);
            if (left) while (pad-- > 0) PUT(' ');
            continue;
        }
        PUT(c);
    }
    if (cap > 0) { if (wide) ((WCHAR*)out)[k < cap ? k : cap - 1] = 0; else ((char*)out)[k < cap ? k : cap - 1] = 0; }
#undef PUT
    return k < cap ? k : cap - 1;
}
EXPORT int wvsprintfA(char* out, const char* f, va_list ap) { return fmt(out, 0, 1024, f, ap); }
EXPORT int wvsprintfW(WCHAR* out, const WCHAR* f, va_list ap) { return fmt(out, 1, 1024, f, ap); }
EXPORT int wsprintfA(char* out, const char* f, ...) { va_list ap; va_start(ap, f); int n = fmt(out, 0, 1024, f, ap); va_end(ap); return n; }
EXPORT int wsprintfW(WCHAR* out, const WCHAR* f, ...) { va_list ap; va_start(ap, f); int n = fmt(out, 1, 1024, f, ap); va_end(ap); return n; }

// --- MessageBox: a real window ----------------------------------------------------------------

static struct { const WCHAR* text; int buttons[3]; int nb; int answer; RECT hit[3]; } mb;

static const char* btn_name(int id) {
    switch (id) { case 1: return "OK"; case 2: return "Cancel"; case 3: return "Abort"; case 4: return "Retry"; case 5: return "Ignore"; case 6: return "Yes"; case 7: return "No"; }
    return "?";
}

static LRESULT mb_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    wnd_t* w = W(h);
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT all = { 0, 0, w->cw, w->ch };
        HBRUSH bg = CreateSolidBrush(RGB_(243, 243, 243)), band = CreateSolidBrush(RGB_(255, 255, 255));
        FillRect(dc, &all, bg);
        RECT top = { 0, 0, w->cw, w->ch - 56 };
        FillRect(dc, &top, band);
        SetBkMode(dc, 1);
        SetTextColor(dc, RGB_(20, 20, 20));
        RECT tr = { 20, 20, w->cw - 20, w->ch - 66 };
        PxDrawTextW(dc, mb.text, -1, &tr, 0x10);
        for (int i = 0; i < mb.nb; i++) {
            RECT b = { w->cw - (mb.nb - i) * 98 - 12, w->ch - 44, w->cw - (mb.nb - i) * 98 + 76, w->ch - 14 };
            mb.hit[i] = b;
            HBRUSH f = CreateSolidBrush(i == 0 ? RGB_(0, 95, 184) : RGB_(253, 253, 253));
            FillRect(dc, &b, f);
            DeleteObject(f);
            HBRUSH e = CreateSolidBrush(RGB_(204, 204, 204));
            FrameRect(dc, &b, e);
            DeleteObject(e);
            SetTextColor(dc, i == 0 ? RGB_(255, 255, 255) : RGB_(20, 20, 20));
            WCHAR n[16];
            a_to_w(btn_name(mb.buttons[i]), n, 16);
            PxDrawTextW(dc, n, -1, &b, 0x25);
        }
        DeleteObject(bg);
        DeleteObject(band);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_LBUTTONUP) {
        POINT p = { (int16_t)(lp & 0xFFFF), (int16_t)((lp >> 16) & 0xFFFF) };
        for (int i = 0; i < mb.nb; i++) if (PtInRect(&mb.hit[i], p)) { mb.answer = mb.buttons[i]; DestroyWindow(h); }
        return 0;
    }
    if (m == WM_KEYDOWN) {
        if (wp == 0x0D) { mb.answer = mb.buttons[0]; DestroyWindow(h); }
        else if (wp == 0x1B) { mb.answer = mb.nb > 1 ? mb.buttons[mb.nb - 1] : mb.buttons[0]; DestroyWindow(h); }
        return 0;
    }
    if (m == WM_CLOSE) { mb.answer = mb.nb > 1 ? mb.buttons[mb.nb - 1] : mb.buttons[0]; DestroyWindow(h); return 0; }
    return DefWindowProcW(h, m, wp, lp);
}

static int message_box(HWND owner, const WCHAR* text, const WCHAR* cap, UINT type) {
    static const int sets[6][3] = { { 1 }, { 1, 2 }, { 3, 4, 5 }, { 6, 7, 2 }, { 6, 7 }, { 4, 2 } };
    static const int counts[6] = { 1, 2, 3, 3, 2, 2 };
    int set = (int)(type & 15);
    if (set > 5) set = 0;
    char line[600];
    int k = w_to_a(cap, line, 200);
    line[k++] = ':'; line[k++] = ' ';
    k += w_to_a(text, line + k, 380);
    line[k++] = '\n'; line[k] = 0;
    PxSay(line);
    px_wnd_screen_t s;
    if (wsys(WND_SCREEN, (int64_t)&s, 0, 0) != 0 || !s.desktop) return sets[set][0];
    static ATOM a;
    if (!a) {
        WNDCLASSEX_ x = { sizeof x, 0, mb_proc, 0, 0, NULL, NULL, NULL, NULL, NULL, L"PxMessageBox", NULL };
        a = reg(&x, 1);
    }
    pxw_memset(&mb, 0, sizeof mb);
    mb.text = text;
    mb.nb = counts[set];
    for (int i = 0; i < mb.nb; i++) mb.buttons[i] = sets[set][i];
    mb.answer = 0;
    int lines = 1 + (int)pxw_wcslen(text ? text : L"") / 46;
    for (int i = 0; text && text[i]; i++) if (text[i] == '\n') lines++;
    if (lines > 20) lines = 20;
    int cw = 420, ch = 20 + lines * 16 + 20 + 56;
    HWND h = CreateWindowExW(0, L"PxMessageBox", cap ? cap : L"", 0x00C80000L /* WS_CAPTION | WS_SYSMENU */,
                             (1280 - cw) / 2 - NC_X, (800 - ch) / 2 - NC_TOP, cw + 2 * NC_X, ch + NC_TOP + NC_BOTTOM,
                             owner, NULL, NULL, NULL);
    if (!h) return sets[set][0];
    ShowWindow(h, 1);
    UpdateWindow(h);
    MSG m;
    while (IsWindow(h) && GetMessageW(&m, NULL, 0, 0)) { TranslateMessage(&m); DispatchMessageW(&m); }
    if (!mb.answer && quit_posted == 0 && !IsWindow(h)) mb.answer = sets[set][0];
    if (m.message == WM_QUIT) PostQuitMessage((int)m.wParam);
    return mb.answer ? mb.answer : sets[set][0];
}
EXPORT int MessageBoxW(HWND h, const WCHAR* t, const WCHAR* c, UINT type) { return message_box(h, t ? t : L"", c ? c : L"Error", type); }
EXPORT int MessageBoxA(HWND h, const char* t, const char* c, UINT type) {
    static WCHAR tw[1024], cw[128];
    a_to_w(t ? t : "", tw, 1024);
    a_to_w(c ? c : "Error", cw, 128);
    return message_box(h, tw, cw, type);
}
EXPORT int MessageBoxExW(HWND h, const WCHAR* t, const WCHAR* c, UINT type, WORD l) { (void)l; return MessageBoxW(h, t, c, type); }
EXPORT int MessageBoxExA(HWND h, const char* t, const char* c, UINT type, WORD l) { (void)l; return MessageBoxA(h, t, c, type); }
EXPORT int MessageBoxTimeoutW(HWND h, const WCHAR* t, const WCHAR* c, UINT type, WORD l, DWORD ms) { (void)l; (void)ms; return MessageBoxW(h, t, c, type); }
// dialogs from resources aren't drawn yet: the program hears that the dialog couldn't start
EXPORT int64_t DialogBoxParamW(HINSTANCE i, const WCHAR* t, HWND p, void* f, LPARAM l) { (void)i; (void)t; (void)p; (void)f; (void)l; set_last_error(1813); return -1; }
EXPORT int64_t DialogBoxParamA(HINSTANCE i, const char* t, HWND p, void* f, LPARAM l) { (void)i; (void)t; (void)p; (void)f; (void)l; set_last_error(1813); return -1; }
EXPORT int64_t DialogBoxIndirectParamW(HINSTANCE i, const void* t, HWND p, void* f, LPARAM l) { (void)i; (void)t; (void)p; (void)f; (void)l; return -1; }
EXPORT HWND CreateDialogParamW(HINSTANCE i, const WCHAR* t, HWND p, void* f, LPARAM l) { (void)i; (void)t; (void)p; (void)f; (void)l; return NULL; }
EXPORT HWND CreateDialogParamA(HINSTANCE i, const char* t, HWND p, void* f, LPARAM l) { (void)i; (void)t; (void)p; (void)f; (void)l; return NULL; }
EXPORT HWND CreateDialogIndirectParamW(HINSTANCE i, const void* t, HWND p, void* f, LPARAM l) { (void)i; (void)t; (void)p; (void)f; (void)l; return NULL; }
EXPORT BOOL EndDialog(HWND h, int64_t r) { (void)r; return DestroyWindow(h); }
EXPORT LRESULT DefDlgProcW(HWND h, UINT m, WPARAM wp, LPARAM lp) { return DefWindowProcW(h, m, wp, lp); }
EXPORT UINT GetDlgItemTextW(HWND h, int id, WCHAR* s, int n) { return (UINT)GetWindowTextW(GetDlgItem(h, id), s, n); }
EXPORT BOOL SetDlgItemTextW(HWND h, int id, const WCHAR* s) { return SetWindowTextW(GetDlgItem(h, id), s); }
EXPORT UINT GetDlgItemInt(HWND h, int id, BOOL* ok, BOOL sg) { (void)h; (void)id; (void)sg; if (ok) *ok = FALSE; return 0; }
EXPORT LRESULT SendDlgItemMessageW(HWND h, int id, UINT m, WPARAM wp, LPARAM lp) { return SendMessageW(GetDlgItem(h, id), m, wp, lp); }
EXPORT LRESULT SendDlgItemMessageA(HWND h, int id, UINT m, WPARAM wp, LPARAM lp) { return SendMessageW(GetDlgItem(h, id), m, wp, lp); }
EXPORT BOOL CheckDlgButton(HWND h, int id, UINT c) { (void)h; (void)id; (void)c; return TRUE; }
EXPORT UINT IsDlgButtonChecked(HWND h, int id) { (void)h; (void)id; return 0; }

EXPORT BOOL ExitWindowsEx(UINT f, DWORD r) { (void)f; (void)r; return FALSE; }
EXPORT BOOL LockWorkStation(void) { return FALSE; }
EXPORT HANDLE GetProcessWindowStation(void) { return (HANDLE)(uintptr_t)0x10030; }
EXPORT BOOL GetUserObjectInformationW(HANDLE h, int i, void* p, DWORD n, DWORD* need) { (void)h; (void)i; if (p && n >= 12) pxw_memset(p, 0, 12); if (need) *need = 12; if (i == 1 && p && n >= 12) ((DWORD*)p)[2] = 1; return TRUE; }   // UOI_FLAGS: WSF_VISIBLE
EXPORT HANDLE GetThreadDesktop(DWORD t) { (void)t; return (HANDLE)(uintptr_t)0x10040; }
EXPORT HANDLE OpenInputDesktop(DWORD f, BOOL i, DWORD a) { (void)f; (void)i; (void)a; return (HANDLE)(uintptr_t)0x10040; }
EXPORT BOOL CloseDesktop(HANDLE h) { (void)h; return TRUE; }
EXPORT BOOL IsWow64Message(void) { return FALSE; }
EXPORT BOOL SetWindowDisplayAffinity(HWND h, DWORD a) { (void)h; (void)a; return TRUE; }
EXPORT BOOL RegisterTouchWindow(HWND h, ULONG f) { (void)h; (void)f; return TRUE; }
EXPORT BOOL GetTitleBarInfo(HWND h, void* t) { (void)h; (void)t; return FALSE; }
EXPORT HWND ChildWindowFromPoint(HWND h, POINT p) { (void)p; return h; }
EXPORT HWND WindowFromPoint(POINT p) { (void)p; return active; }
EXPORT HWND GetLastActivePopup(HWND h) { return h; }
EXPORT BOOL IsHungAppWindow(HWND h) { (void)h; return FALSE; }
EXPORT HWND GetNextDlgTabItem(HWND d, HWND c, BOOL p) { (void)d; (void)p; return c; }
EXPORT BOOL ScrollWindow(HWND h, int x, int y, const RECT* r, const RECT* c) { (void)x; (void)y; (void)r; (void)c; return InvalidateRect(h, NULL, TRUE); }
EXPORT int ScrollWindowEx(HWND h, int x, int y, const RECT* r, const RECT* c, HRGN g, RECT* u, UINT f) { (void)x; (void)y; (void)r; (void)c; (void)g; (void)u; (void)f; InvalidateRect(h, NULL, TRUE); return 2; }
EXPORT int SetScrollInfo(HWND h, int b, const void* i, BOOL r) { (void)h; (void)b; (void)i; (void)r; return 0; }
EXPORT BOOL GetScrollInfo(HWND h, int b, void* i) { (void)h; (void)b; (void)i; return FALSE; }
EXPORT int SetScrollPos(HWND h, int b, int p, BOOL r) { (void)h; (void)b; (void)p; (void)r; return 0; }
EXPORT int GetScrollPos(HWND h, int b) { (void)h; (void)b; return 0; }
EXPORT BOOL SetScrollRange(HWND h, int b, int a, int c, BOOL r) { (void)h; (void)b; (void)a; (void)c; (void)r; return TRUE; }
EXPORT BOOL ShowScrollBar(HWND h, int b, BOOL s) { (void)h; (void)b; (void)s; return TRUE; }
EXPORT BOOL CreateCaret(HWND h, HBITMAP b, int w, int hh) { (void)h; (void)b; (void)w; (void)hh; return TRUE; }
EXPORT BOOL DestroyCaret(void) { return TRUE; }
EXPORT BOOL ShowCaret(HWND h) { (void)h; return TRUE; }
EXPORT BOOL HideCaret(HWND h) { (void)h; return TRUE; }
EXPORT BOOL SetCaretPos(int x, int y) { (void)x; (void)y; return TRUE; }
EXPORT HANDLE SetWindowsHookExW(int id, void* f, HINSTANCE m, DWORD t) { (void)id; (void)f; (void)m; (void)t; return (HANDLE)(uintptr_t)0x10050; }
EXPORT HANDLE SetWindowsHookExA(int id, void* f, HINSTANCE m, DWORD t) { (void)id; (void)f; (void)m; (void)t; return (HANDLE)(uintptr_t)0x10050; }
EXPORT BOOL UnhookWindowsHookEx(HANDLE h) { (void)h; return TRUE; }
EXPORT LRESULT CallNextHookEx(HANDLE h, int c, WPARAM w, LPARAM l) { (void)h; (void)c; (void)w; (void)l; return 0; }
EXPORT HANDLE SetWinEventHook(DWORD a, DWORD b, HMODULE m, void* f, DWORD p, DWORD t, DWORD fl) { (void)a; (void)b; (void)m; (void)f; (void)p; (void)t; (void)fl; return (HANDLE)(uintptr_t)0x10060; }
EXPORT BOOL UnhookWinEvent(HANDLE h) { (void)h; return TRUE; }
EXPORT HANDLE RegisterDeviceNotificationW(HANDLE r, void* f, DWORD fl) { (void)r; (void)f; (void)fl; return (HANDLE)(uintptr_t)0x10070; }
EXPORT BOOL UnregisterDeviceNotification(HANDLE h) { (void)h; return TRUE; }
EXPORT HANDLE RegisterPowerSettingNotification(HANDLE r, const void* g, DWORD f) { (void)r; (void)g; (void)f; return (HANDLE)(uintptr_t)0x10080; }
EXPORT BOOL UnregisterPowerSettingNotification(HANDLE h) { (void)h; return TRUE; }
EXPORT BOOL ChangeWindowMessageFilterEx(HWND h, UINT m, DWORD a, void* f) { (void)h; (void)m; (void)a; (void)f; return TRUE; }
EXPORT BOOL ChangeWindowMessageFilter(UINT m, DWORD a) { (void)m; (void)a; return TRUE; }
EXPORT BOOL GetLastInputInfo(void* p) { if (p) ((DWORD*)p)[1] = (DWORD)now_ms(); return TRUE; }
EXPORT DWORD WaitForInputIdle(HANDLE h, DWORD ms) { (void)h; (void)ms; return 0; }
EXPORT BOOL GetGUIThreadInfo(DWORD t, void* g) { (void)t; (void)g; return FALSE; }

int __stdcall DllMain(void* h, DWORD reason, void* r) { (void)h; (void)reason; (void)r; return 1; }
