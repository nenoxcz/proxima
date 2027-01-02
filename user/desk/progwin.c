// progwin.c - programs' windows on the desktop (stage 73, Window Hop).
//
// The kernel keeps a list of the windows programs made (abi/pxwnd.h). Each
// one becomes a desktop window like the apps' own, with the desktop's title
// bar, shadow and traffic lights; its body shows the program's newest frame,
// which the kernel maps into the desktop (nothing is copied but the pixels
// that go on the screen). Keys go to the program whose window is in front,
// as the keyboard's own key-down and key-up codes, with the pointer's moves
// and clicks inside the body; the close button asks the program to close.
// The title bar names the program as the kernel knows it, beside the title
// the program chose, so one program can't pass for another.
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "desk.h"
#include "../../abi/pxwnd.h"
#include "mixer.h"

#define NPROG 32

typedef struct {
    int used, seen;
    px_wnd_info_t in;
    uint32_t* va;                   // its frames, mapped here
    uint32_t mapped_change;         // the size and frames va was mapped for
    int mw, mh, mst, mnb;
    uint32_t acked;                 // the frame we told the kernel we showed
    int wid;                        // the desktop window (win_t id), 0: none yet
    int bx, by, bw, bh;             // the body we last told the program about
    int buttons;
    int mx, my;
    char label[96];
} prog_t;

static prog_t pg[NPROG];
static uint32_t focus_id;
static int any;

static long wcall(long op, px_desk_text_t* t) { return sys_desk(op, t); }

static void send(prog_t* p, px_wnd_ev_t* e) {
    e->id = p->in.id;
    px_desk_text_t t = { (uint64_t)(uintptr_t)e, 0, 0, 0 };
    wcall(DESK_WEVENT, &t);
}

static void unmap(prog_t* p) {
    if (!p->va) return;
    px_desk_text_t t = { 0, 0, 0, (uint64_t)(uintptr_t)p->va };
    wcall(DESK_WUNMAP, &t);
    p->va = NULL;
}

static void map(prog_t* p) {
    unmap(p);
    px_desk_text_t t = { 0, 0, 0, p->in.id };
    long va = wcall(DESK_WMAP, &t);
    p->va = va > 0 ? (uint32_t*)(uintptr_t)va : NULL;
    p->mw = (int)p->in.w; p->mh = (int)p->in.h; p->mst = (int)p->in.stride; p->mnb = (int)p->in.nbuf;
}

static void make_label(prog_t* p) {
    char prog[17];
    memcpy(prog, p->in.prog, 16);
    prog[16] = 0;
    for (char* c = prog; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
    if (p->in.title[0] && strcasecmp(p->in.title, prog)) snprintf(p->label, sizeof p->label, "%.60s  \xC2\xB7  %s", p->in.title, prog);
    else snprintf(p->label, sizeof p->label, "%s", prog);
}

static prog_t* of(win_t* w) {
    if (!w || w->app != A_PROGRAM || w->prog < 0 || w->prog >= NPROG || !pg[w->prog].used) return NULL;
    return &pg[w->prog];
}

const char* prog_title(win_t* w) { prog_t* p = of(w); return p ? p->label : "Program"; }
int prog_resizable(win_t* w) { prog_t* p = of(w); return p && !(p->in.flags & WND_F_NOSIZE); }
int prog_count(void) { return any; }

void prog_close(win_t* w) {
    prog_t* p = of(w);
    if (!p) return;
    px_wnd_ev_t e = { 0 };
    e.kind = WND_EV_CLOSE;
    send(p, &e);
}

static int title_h(void) { return P.chrome ? 40 : 42; }

// the kernel's list against ours: new windows, changes, new frames, windows gone
void prog_poll(void) {
    px_wnd_info_t in[NPROG];
    px_desk_text_t t = { (uint64_t)(uintptr_t)in, sizeof in, 0, 0 };
    long n = wcall(DESK_WLIST, &t);
    if (n < 0) n = 0;
    for (int i = 0; i < NPROG; i++) pg[i].seen = 0;
    any = 0;
    for (long k = 0; k < n; k++) {
        prog_t* p = NULL;
        for (int i = 0; i < NPROG; i++) if (pg[i].used && pg[i].in.id == in[k].id) p = &pg[i];
        int fresh = 0;
        if (!p) {
            for (int i = 0; i < NPROG; i++) if (!pg[i].used) { p = &pg[i]; break; }
            if (!p) continue;
            memset(p, 0, sizeof *p);
            p->used = 1;
            fresh = 1;
        }
        uint32_t oldchange = p->in.change;
        int olds = (p->in.flags & WND_F_SHOWN) != 0;
        px_wnd_info_t was = p->in;
        p->in = in[k];
        p->seen = 1;
        if (p->in.flags & WND_F_AUDIO) {
            // a program's sound (stage 81): never a window, its memory goes to the mixer
            if (fresh || (int)p->in.w != p->mw || (int)p->in.h != p->mh) { mix_stream_gone((int)(p - pg)); map(p); mix_stream_set((int)(p - pg), p->va, p->in.pid); }
            continue;
        }
        any++;
        if (fresh || (int)p->in.w != p->mw || (int)p->in.h != p->mh || (int)p->in.stride != p->mst || (int)p->in.nbuf != p->mnb) map(p);
        if (fresh || oldchange != p->in.change || strcmp(was.title, p->in.title)) make_label(p);
        win_t* w = p->wid ? shell_win_by_id(p->wid) : NULL;
        int shown = (p->in.flags & WND_F_SHOWN) != 0;
        if (!w && shown) {
            w = shell_prog_open((int)(p - pg), (int)p->in.w, (int)p->in.h + title_h(), p->in.x, p->in.y - title_h());
            if (w) p->wid = w->id;
        }
        if (w) {
            if (shown != olds && !fresh) shell_prog_show(w, shown);
            // the program's size is the window's (unless the person just made it fill the screen)
            if (!w->max && (w->w != (int)p->in.w || w->h != (int)p->in.h + title_h())) {
                damage(R(w->x - 70, w->y - 50, (w->w > (int)p->in.w ? w->w : (int)p->in.w) + 140,
                         (w->h > (int)p->in.h + title_h() ? w->h : (int)p->in.h + title_h()) + 150));
                w->w = (int)p->in.w;
                w->h = (int)p->in.h + title_h();
            }
            rect_t b = win_body(w);
            if (p->in.dw > 0 || fresh || oldchange != p->in.change)
                damage(p->in.dw > 0 && oldchange == p->in.change ? R(b.x + p->in.dx, b.y + p->in.dy, p->in.dw, p->in.dh) : b);
        }
    }
    for (int i = 0; i < NPROG; i++) {
        prog_t* p = &pg[i];
        if (!p->used || p->seen) continue;
        if (p->in.flags & WND_F_AUDIO) mix_stream_gone((int)(p - pg));
        unmap(p);
        win_t* w = p->wid ? shell_win_by_id(p->wid) : NULL;
        if (w) shell_prog_gone(w);
        if (focus_id == p->in.id) focus_id = 0;
        p->used = 0;
    }
}

// where each window is and how big, for its program; frames on the screen
void prog_after_frame(int locked) {
    for (int i = 0; i < NPROG; i++) {
        prog_t* p = &pg[i];
        if (!p->used) continue;
        win_t* w = p->wid ? shell_win_by_id(p->wid) : NULL;
        if (w) {
            rect_t b = win_body(w);
            if (b.x != p->bx || b.y != p->by) {
                px_wnd_ev_t e = { 0 };
                e.kind = WND_EV_MOVE; e.x = b.x; e.y = b.y;
                send(p, &e);
                p->bx = b.x; p->by = b.y;
            }
            if ((b.w != p->bw || b.h != p->bh) && !(p->in.flags & WND_F_NOSIZE) && (b.w != (int)p->in.w || b.h != (int)p->in.h)) {
                px_wnd_ev_t e = { 0 };
                e.kind = WND_EV_SIZE; e.x = b.w; e.y = b.h;
                send(p, &e);
            }
            p->bw = b.w; p->bh = b.h;
        }
        // frames: shown (or nowhere to show them): the program may go on
        if (p->in.frame != p->acked) {
            px_desk_text_t t = { 0, p->in.frame, 0, p->in.id };
            wcall(DESK_WSHOWN, &t);
            p->acked = p->in.frame;
        }
    }
    (void)locked;
}

// the body: the newest frame, inside the window's rounded corners
void prog_draw(win_t* w, rect_t body) {
    prog_t* p = of(w);
    rect_t c = rect_and(body, clip);
    if (rect_empty(c)) return;
    if (!p || !p->va) { fill_rect(body, HEX(0x000000)); return; }
    uint32_t* src = p->va + (size_t)p->in.front * p->in.stride * p->in.h;
    int fw = (int)p->in.w, fh = (int)p->in.h, st = (int)p->in.stride;
    rect_t wr = R(body.x, body.y - title_h(), body.w, body.h + title_h());
    const float rad = 14;
    for (int y = c.y; y < c.y + c.h; y++) {
        int sy = y - body.y;
        uint32_t* out = fb + (size_t)y * SW;
        int x0 = c.x, x1 = c.x + c.w;
        // the window's bottom corners are round
        int from_bottom = wr.y + wr.h - 1 - y;
        if (from_bottom < rad) {
            float dy = rad - from_bottom - 0.5f;
            int in = (int)(rad - sqrtf(rad * rad - dy * dy) + 0.5f);
            if (x0 < wr.x + in) x0 = wr.x + in;
            if (x1 > wr.x + wr.w - in) x1 = wr.x + wr.w - in;
        }
        if (sy >= fh) { for (int x = x0; x < x1; x++) out[x] = 0xFF000000u; continue; }
        const uint32_t* s = src + (size_t)sy * st;
        int x = x0;
        for (; x < x1 && x - body.x < fw; x++) out[x] = s[x - body.x] | 0xFF000000u;
        for (; x < x1; x++) out[x] = 0xFF000000u;
    }
}

static int blocked(int locked, int overlay) { return locked || overlay; }

// the pointer: 1 when a button change went to the program in front
int prog_pointer(win_t* f, int x, int y, int buttons, int locked, int overlay) {
    prog_t* p = of(f);
    px_desk_text_t t = { 0, 0, 0, (uint64_t)(uint32_t)x | ((uint64_t)(uint32_t)y << 32) };
    wcall(DESK_WPTR, &t);
    if (!p || blocked(locked, overlay)) return 0;
    rect_t b = win_body(f);
    int inside = in_rect(b, x, y);
    if (!inside && !p->buttons) return 0;              // a drag that began inside keeps going to it
    int bx = x - b.x, by = y - b.y;
    int changed = buttons != p->buttons;
    if (!changed && bx == p->mx && by == p->my) return 0;
    px_wnd_ev_t e = { 0 };
    e.kind = WND_EV_MOUSE;
    e.x = bx; e.y = by;
    e.buttons = (int16_t)buttons;
    e.down = changed ? 1 : 0;
    send(p, &e);
    p->buttons = buttons;
    p->mx = bx; p->my = by;
    return changed;
}

// the keyboard's own codes (set 1) to the program in front; none when something else has the keys
void prog_keys(win_t* f, int locked, int overlay) {
    uint8_t raw[256];
    px_desk_text_t t = { (uint64_t)(uintptr_t)raw, sizeof raw, 0, 0 };
    long n = wcall(DESK_RAWKEY, &t);
    prog_t* p = of(f);
    if (n <= 0) return;
    if (!p || blocked(locked, overlay)) { memset(raw, 0, sizeof raw); return; }
    static int ext;
    for (long i = 0; i < n; i++) {
        uint8_t c = raw[i];
        if (c == 0xE0) { ext = 1; continue; }
        if (c == 0xE1) { ext = 0; continue; }          // Pause: not passed on
        uint32_t code = (c & 0x7F) | (ext ? 0x100 : 0);
        ext = 0;
        if (code == 0x2A + 0x100 || code == 0x36 + 0x100) continue;   // the fake shifts of some extended keys
        if (code == 0x58) continue;                                   // F12 belongs to the system
        px_wnd_ev_t e = { 0 };
        e.kind = WND_EV_KEY;
        e.scan = code;
        e.down = (c & 0x80) ? 0 : 1;
        send(p, &e);
    }
    memset(raw, 0, sizeof raw);
}

// the window in front changed: the programs hear who has the keys now
void prog_focus(win_t* f, int locked, int overlay) {
    prog_t* p = of(f);
    uint32_t now = p && !blocked(locked, overlay) ? p->in.id : 0;
    if (now == focus_id) return;
    for (int i = 0; i < NPROG; i++) if (pg[i].used && pg[i].in.id == focus_id) {
        px_wnd_ev_t e = { 0 };
        e.kind = WND_EV_FOCUS; e.down = 0;
        send(&pg[i], &e);
        if (pg[i].buttons) { px_wnd_ev_t m = { 0 }; m.kind = WND_EV_MOUSE; m.x = pg[i].mx; m.y = pg[i].my; m.down = 1; send(&pg[i], &m); pg[i].buttons = 0; }
    }
    if (p && now) {
        px_wnd_ev_t e = { 0 };
        e.kind = WND_EV_FOCUS; e.down = 1;
        send(p, &e);
    }
    focus_id = now;
}

void prog_show_event(win_t* w, int shown) {
    prog_t* p = of(w);
    if (!p) return;
    px_wnd_ev_t e = { 0 };
    e.kind = WND_EV_SHOW; e.down = (uint16_t)shown;
    send(p, &e);
}
