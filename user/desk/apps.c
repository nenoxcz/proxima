// apps.c - the app windows' bodies (apps.jsx). Terminal is the kernel's
// console; File Explorer shows the disk; System Monitor, Settings and the
// Control Center read the kernel's numbers. The AI apps of the design
// (LOGOS, Studio, Model Manager, Project Launcher) are not
// in Proxima yet: their windows say so instead of showing sample data.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <pthread.h>
#include "desk.h"
#include "shelf.h"
#include "lock.h"

float text_tnum(int f, float size, float x, float y, col_t c, const char* s, float ls);
float text_tnum_w(int f, float size, const char* s, float ls);
extern float cpu_hist_pub[40];
static float mem_hist[40], disk_hist[40];

static void card(float x, float y, float w, float h) {
    fill_rrect(x, y, w, h, 14, T.surface);
    hairline_rrect(x, y, w, h, 14, T.hairline);
}

void fmt_size(uint64_t b, char* out, int cap) {
    if (b < 1024) snprintf(out, (size_t)cap, "%u B", (unsigned)b);
    else if (b < 1024 * 1024) snprintf(out, (size_t)cap, "%u KB", (unsigned)((b + 1023) / 1024));
    else if (b < 1024ull * 1024 * 1024) snprintf(out, (size_t)cap, "%.1f MB", b / 1048576.0);
    else snprintf(out, (size_t)cap, "%.1f GB", b / 1073741824.0);
}

// --- Terminal: the console -------------------------------------------------------------
static void term_line(float x, float y, const char* s, int cur) {
    col_t green = HEX(0x34d27b), blue = HEX(0x5aa7ff), fg = HEX(0xd6d6dc), out = HEX(0x9a9aa6);
    const char* pr = "proxima> ";
    size_t pn = strlen(pr);
    // the console's prompt, "user@host:/path $ ": the account in green, the folder in blue (stage 80)
    const char* at = strchr(s, '@'), *co = at ? strchr(at, ':') : NULL, *dl = co ? strstr(co, " $ ") : NULL;
    if (!dl && co) { dl = strstr(co, " # "); }
    if (!dl && co) { size_t L = strlen(co); if (L >= 2 && (!strcmp(co + L - 2, " $") || !strcmp(co + L - 2, " #"))) dl = co + L - 2; }
    if (at && co && dl && at > s && at - s < 32 && !memchr(s, ' ', (size_t)(at - s))) {
        char a[64], b2[160];
        snprintf(a, sizeof a, "%.*s", (int)(co - s), s);
        snprintf(b2, sizeof b2, "%.*s", (int)(dl - co - 1), co + 1);
        float xx = x + text(F_MONO, 13, x, y, green, a);
        xx += text(F_MONO, 13, xx, y, out, ":");
        xx += text(F_MONO, 13, xx, y, blue, b2);
        xx += text(F_MONO, 13, xx, y, out, dl[1] == '#' ? " #" : " $");
        const char* rest = dl[2] ? dl + 3 : "";
        float tx = xx + text_w(F_MONO, 13, " ");
        float e = text(F_MONO, 13, tx, y, cur ? HEX(0xFFFFFF) : fg, rest);
        if (cur) fill_rrect(tx + e + 1, y + 2, 7.5f, 16, 1.5f, with_alpha(HEX(0xFFFFFF), 0.8f));
    } else if (!strncmp(s, pr, pn)) {
        float w = text(F_MONO, 13, x, y, green, "proxima>");
        float tx = x + w + text_w(F_MONO, 13, " ");
        float e = text(F_MONO, 13, tx, y, cur ? HEX(0xFFFFFF) : fg, s + pn);
        if (cur) fill_rrect(tx + e + 1, y + 2, 7.5f, 16, 1.5f, with_alpha(HEX(0xFFFFFF), 0.8f));
    } else {
        float e = text(F_MONO, 13, x, y, cur ? fg : out, s);
        if (cur) fill_rrect(x + e + 1, y + 2, 7.5f, 16, 1.5f, with_alpha(HEX(0xFFFFFF), 0.8f));
    }
}

// One console line as rows of at most `maxc` characters, broken at a space
// where one is near the end. Returns how many rows; fills starts/lengths.
static int term_rows(const char* s, int maxc, int* st, int* ln, int cap) {
    int n = (int)strlen(s), k = 0, p = 0;
    do {
        int len = n - p;
        if (len > maxc) {
            len = maxc;
            for (int j = maxc; j > maxc * 2 / 3; j--) if (s[p + j] == ' ') { len = j + 1; break; }
        }
        if (k < cap) { st[k] = p; ln[k] = len; }
        k++; p += len;
    } while (p < n);
    return k;
}

static void terminal_draw(win_t* w, rect_t b) {
    fill_rect(b, RGBA(12, 12, 15, 235));
    float lh = 13 * 1.65f, x = b.x + 16, top = b.y + 16;
    int rows = (int)((b.h - 32) / lh);
    int maxc = (int)((b.w - 32) / text_w(F_MONO, 13, "M"));
    if (maxc < 20) maxc = 20;
    char cur[80];
    sys_cur_line(cur, sizeof cur);
    // from the newest line back, until the window (and the scroll) is filled
    int hist = rows - (w->scroll == 0), need = hist + w->scroll, have = 0, i = tl_n;
    while (i > 0 && have < need) {
        int st[8], ln[8];
        have += term_rows(tl[i - 1], maxc, st, ln, 8);
        i--;
    }
    int skip = have > need ? have - need : 0;   // rows of the first line above the window
    float y = top;
    int drawn = 0;
    for (; i < tl_n && drawn < hist; i++) {
        int st[8], ln[8];
        int k = term_rows(tl[i], maxc, st, ln, 8);
        for (int r = 0; r < k && r < 8 && drawn < hist; r++) {
            if (skip) { skip--; continue; }
            char tmp[160];
            memcpy(tmp, tl[i] + st[r], (size_t)ln[r]); tmp[ln[r]] = 0;
            if (r == 0) term_line(x, y + 2, tmp, 0);
            else text(F_MONO, 13, x, y + 2, HEX(0x9a9aa6), tmp);
            y += lh; drawn++;
        }
    }
    if (w->scroll == 0) term_line(x, y + 2, cur, 1);
    if (si.asking) {
        float bw = 300;
        fill_rrect(b.x + b.w - bw - 12, b.y + b.h - 40, bw, 28, 8, with_alpha(T.accent, 0.9f));
        text(F_MED, 12.5f, b.x + b.w - bw, b.y + b.h - 34, HEX(0xFFFFFF), "A program asks: press y or n on the keyboard");
    }
}

static int terminal_key(win_t* w, char c) {
    (void)w;
    if (si.asking) return 1;   // the question takes the keyboard's own keys (the kernel reads them)
    sys_type(&c, 1);
    w->scroll = 0;
    return 1;
}

// --- File Explorer: the disk ---------------------------------------------------------------
typedef struct { char n[96]; int dir; uint64_t size; } fent_t;
static fent_t* ents;
static int nents, ents_for = -1;
static char ents_path[256];

static int fcmp(const void* a, const void* b) {
    const fent_t* x = a; const fent_t* y = b;
    if (x->dir != y->dir) return y->dir - x->dir;
    return strcasecmp(x->n, y->n);
}

static void finder_load(win_t* w) {
    if (ents_for == w->id && !strcmp(ents_path, w->path)) return;
    if (!ents) ents = malloc(sizeof *ents * 300);
    nents = 0;
    DIR* d = opendir(w->path);
    if (d) {
        struct dirent* e;
        while ((e = readdir(d)) && nents < 300) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            fent_t* f = &ents[nents++];
            snprintf(f->n, sizeof f->n, "%s", e->d_name);
            char p[512];
            snprintf(p, sizeof p, "%s%s%s", w->path, strcmp(w->path, "/") ? "/" : "", e->d_name);
            struct stat st;
            if (stat(p, &st) == 0) { f->dir = S_ISDIR(st.st_mode); f->size = (uint64_t)st.st_size; }
            else { f->dir = e->d_type == DT_DIR; f->size = 0; }
        }
        closedir(d);
    }
    qsort(ents, (size_t)nents, sizeof *ents, fcmp);
    ents_for = w->id;
    snprintf(ents_path, sizeof ents_path, "%s", w->path);
}

void finder_refresh(void) { ents_for = -1; }

// where a file dragged over File Explorer would go: the folder under the
// pointer, else the folder the window shows (stage 78)
static int finder_grid_at(win_t* w, rect_t b, int x, int y);
int finder_drop_dir(win_t* w, rect_t b, int x, int y, char* out, int cap) {
    if (w->app != A_FINDER || !in_rect(R(b.x + 189, b.y, b.w - 189, b.h), x, y)) return 0;
    finder_load(w);
    int i = finder_grid_at(w, b, x, y);
    if (i >= 0 && ents[i].dir) snprintf(out, (size_t)cap, "%s%s%s", w->path, strcmp(w->path, "/") ? "/" : "", ents[i].n);
    else snprintf(out, (size_t)cap, "%s", w->path);
    return 1;
}

static const char* kind_of(const fent_t* f) {
    if (f->dir) return "folder";
    const char* e = strrchr(f->n, '.');
    if (e && (!strcasecmp(e,".mp3") || !strcasecmp(e,".wav"))) return "music";
    if (e && (!strcasecmp(e, ".png") || !strcasecmp(e, ".jpg") || !strcasecmp(e, ".jpeg") || !strcasecmp(e, ".webp"))) return "image";
    return "doc";
}

typedef struct { const char* h; const char* ic; const char* label; const char* path; } place_t;
static const place_t PLACES[] = {
    { "Favorites", NULL, NULL, NULL }, { NULL, "disk", "Disk", "/" }, { NULL, "folder-sm", "Apps", "/APPS" },
    { NULL, "user", "Homes", "/HOME" }, { "Locations", NULL, NULL, NULL }, { NULL, "cpu", "System", "/SYSTEM" },
    { NULL, "folder-sm", "Boot (EFI)", "/EFI" },
    { NULL, "pictures", "Camera", "/CAMERA" }, { NULL, "pictures", "Wallpapers", "/WALLS" },
};
#define NPLACES ((int)(sizeof PLACES / sizeof PLACES[0]))

// File Explorer's own art (stage 80): a two-tone folder with a sheet
// peeking out, and a page with a folded corner and a coloured tag that
// says what the file is.
static void folder_art(float x, float y, float s) {
    col_t back = mix(T.accent, HEX(0x000000), 0.28f), top = mix(T.accent, HEX(0xffffff), 0.30f);
    fill_rrect(x + s * 0.04f, y, s * 0.40f, s * 0.2f, s * 0.06f, back);
    fill_rrect(x, y + s * 0.08f, s, s * 0.66f, s * 0.08f, back);
    fill_rrect(x + s * 0.09f, y + s * 0.14f, s * 0.82f, s * 0.4f, s * 0.04f, RGBA(246, 248, 252, 235));
    grad_rrect(x, y + s * 0.22f, s, s * 0.54f, s * 0.08f, top, T.accent, 180);
    line_h((int)(x + s * 0.08f), (int)(y + s * 0.22f + 1), (int)(s * 0.84f), RGBA(255, 255, 255, 70));
}
static void file_tag(const fent_t* f, char* out, int cap, col_t* c) {
    const char* e = strrchr(f->n, '.');
    const char* k = kind_of(f);
    *c = !strcmp(k, "image") ? HEX(0x34c77b) : !strcmp(k, "music") ? HEX(0xff4f7b) : HEX(0x6b7488);
    if (e && (!strcasecmp(e, ".txt") || !strcasecmp(e, ".md") || !strcasecmp(e, ".csv") || !strcasecmp(e, ".cfg"))) *c = HEX(0x3a8dff);
    if (e && (!strcasecmp(e, ".exe") || !strcasecmp(e, ".elf") || !strcasecmp(e, ".dll") || !strcasecmp(e, ".efi"))) *c = HEX(0x8a63ff);
    if (e && (!strcasecmp(e, ".zip") || !strcasecmp(e, ".gz") || !strcasecmp(e, ".tar"))) *c = HEX(0xf0a23a);
    int n = 0;
    if (e && e != f->n && strlen(e + 1) <= 4) for (const char* q = e + 1; *q && n < cap - 1; q++) out[n++] = (*q >= 'a' && *q <= 'z') ? *q - 32 : *q;
    out[n] = 0;
}
static void page_art(const fent_t* f, float x, float y, float h) {
    float w = h * 0.78f, fold = w * 0.3f;
    col_t page = P.theme ? HEX(0xffffff) : HEX(0xe9edf3), edge = P.theme ? RGBA(0, 0, 0, 40) : RGBA(0, 0, 0, 90);
    shadow(x, y, w, h, h * 0.08f, 1, 3, 0, RGBA(0, 0, 0, 50));
    fill_rrect(x, y, w, h, h * 0.08f, page);
    fill_rrect(x + w - fold, y, fold, fold, h * 0.06f, mix(page, HEX(0x000000), 0.16f));
    hairline_rrect(x, y, w, h, h * 0.08f, edge);
    for (int i = 0; i < 3; i++) fill_rrect(x + w * 0.16f, y + h * (0.34f + i * 0.12f), w * (i == 2 ? 0.44f : 0.66f), h * 0.035f, 1, RGBA(120, 128, 142, 110));
    char tag[8]; col_t c;
    file_tag(f, tag, sizeof tag, &c);
    if (tag[0]) {
        float ts = h * 0.2f, tw = text_w(F_BOLD, ts, tag) + h * 0.16f;
        fill_rrect(x + (w - tw) / 2, y + h * 0.7f, tw, h * 0.2f, h * 0.05f, c);
        text_c(F_BOLD, ts, x + w / 2, y + h * 0.7f + h * 0.005f, HEX(0xffffff), tag);
    } else fill_rrect(x + w * 0.16f, y + h * 0.72f, w * 0.3f, h * 0.12f, h * 0.04f, c);
}
static void file_art(const fent_t* f, float cx, float y, float size) {
    if (f->dir) folder_art(cx - size / 2, y + size * 0.1f, size);
    else page_art(f, cx - size * 0.78f * 0.44f, y, size * 0.88f);
}

// the window's view (0 icons, 1 list) and the folder to go forward to
static int fview[64];
static char ffwd[16][256];
static void finder_go(win_t* w, const char* path) {
    if (strcmp(path, w->path)) snprintf(ffwd[w->id & 15], sizeof ffwd[0], "%s", "");
    snprintf(w->path, sizeof w->path, "%s", path);
    w->pick[0] = 0; w->scroll = 0;
}
static int finder_back(win_t* w) {
    if (!strcmp(w->path, "/")) return 0;
    snprintf(ffwd[w->id & 15], sizeof ffwd[0], "%s", w->path);
    char* s = strrchr(w->path, '/');
    if (s == w->path) w->path[1] = 0; else if (s) *s = 0;
    w->pick[0] = 0; w->scroll = 0;
    return 1;
}
static int finder_fwd(win_t* w) {
    char* f = ffwd[w->id & 15];
    size_t l = strlen(w->path);
    if (!f[0] || strncmp(f, w->path, l) || (l > 1 && f[l] != '/')) return 0;
    // one folder deeper toward where the window came back from
    char* e = strchr(f + (l > 1 ? l + 1 : 1), '/');
    char nxt[256];
    snprintf(nxt, sizeof nxt, "%.*s", e ? (int)(e - f) : (int)strlen(f), f);
    snprintf(w->path, sizeof w->path, "%s", nxt);
    w->pick[0] = 0; w->scroll = 0;
    return 1;
}
enum { FTOOL = 52, FPATH = 30, FROW = 30 };
// the path bar's pieces: the disk, then each folder on the way
static int crumbs(win_t* w, float x0, float y, int draw, int px, int py, char* to, int cap) {
    float x = x0;
    const char* p = w->path;
    char acc[256] = "/";
    const char* parts[16]; int lens[16], n = 0;
    for (const char* q = p + 1; *q && n < 16;) {
        const char* e = strchr(q, '/');
        int l = e ? (int)(e - q) : (int)strlen(q);
        parts[n] = q; lens[n++] = l;
        q += l + (e ? 1 : 0);
    }
    for (int i = -1; i < n; i++) {
        char nm[96];
        if (i < 0) snprintf(nm, sizeof nm, "Disk"); else snprintf(nm, sizeof nm, "%.*s", lens[i] > 95 ? 95 : lens[i], parts[i]);
        if (i >= 0) { size_t al = strlen(acc); snprintf(acc + al, sizeof acc - al, "%s%s", al > 1 ? "/" : "", nm); }
        int last = i == n - 1;
        float ww = (i < 0 ? 18 : 0) + text_w(last ? F_SEMI : F_REG, 12, nm);
        if (draw) {
            if (i < 0) icon("disk", x, y + 6, 13, 1.8f, T.muted);
            text(last ? F_SEMI : F_REG, 12, x + (i < 0 ? 18 : 0), y + 7, last ? T.text : T.muted, nm);
        } else if (px >= x - 4 && px < x + ww + 4 && py >= y && py < y + FPATH) { snprintf(to, (size_t)cap, "%s", acc); return 1; }
        x += ww;
        if (!last) { if (draw) icon("chevron-r", x + 3, y + 9, 10, 2, T.muted); x += 16; }
    }
    return 0;
}

static int finder_cols(rect_t m) { int c = (m.w - 36 + 6) / (112 + 6); return c < 1 ? 1 : c; }

static void finder_draw(win_t* w, rect_t b) {
    finder_load(w);
    rect_t side = R(b.x, b.y, 188, b.h);
    fill_rect(side, T.titlebar);
    line_v(b.x + 188, b.y, b.h, with_alpha(T.hairline_soft, 0.6f));
    float y = b.y + 10;
    for (int i = 0; i < NPLACES; i++) {
        if (PLACES[i].h) {
            char up[32];
            snprintf(up, sizeof up, "%s", PLACES[i].h);
            for (char* p = up; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
            text_ls(F_SEMI, 11, b.x + 8 + 8, y + 12, T.muted, up, 0.4f);
            y += 12 + 14 + 4;
            continue;
        }
        size_t pl = strlen(PLACES[i].path);
        int on = !strncmp(w->path, PLACES[i].path, pl) && (pl == 1 ? 1 : (w->path[pl] == 0 || w->path[pl] == '/'));
        if (on && pl == 1) for (int j = 0; j < NPLACES; j++) if (PLACES[j].path && strlen(PLACES[j].path) > 1 && !strncmp(w->path, PLACES[j].path, strlen(PLACES[j].path))) on = 0;
        if (on) fill_rrect(b.x + 8, y, 172, 30, 7, T.accent_soft);
        col_t c = on ? T.accent : T.text;
        icon(PLACES[i].ic, b.x + 16, y + 7, 16, 2, c);
        text(F_MED, 13.5f, b.x + 16 + 25, y + 6, c, PLACES[i].label);
        y += 32;
    }
    rect_t m = R(b.x + 189, b.y, b.w - 189, b.h);
    clip_push(m);
    // the toolbar: back and forward, the folder's name, icons or a list
    int deep = strcmp(w->path, "/") != 0;
    char* fw = ffwd[w->id & 15];
    size_t pl = strlen(w->path);
    int can_fwd = fw[0] && !strncmp(fw, w->path, pl) && (pl == 1 || fw[pl] == '/') && strlen(fw) > pl;
    for (int k = 0; k < 2; k++) {
        int on = k ? can_fwd : deep;
        rect_t br = R(m.x + 14 + k * 30, m.y + 12, 28, 28);
        if (on && in_rect(br, mouse_x, mouse_y)) fill_rrect(br.x, br.y, br.w, br.h, 7, T.hairline_soft);
        icon(k ? "chevron-r" : "chevron-l", br.x + 5, br.y + 5, 18, 2.2f, on ? T.text : with_alpha(T.muted, 0.45f));
    }
    const char* last = strrchr(w->path, '/');
    const char* title = !deep ? "Disk" : last ? last + 1 : w->path;
    char tcut[96];
    text_fit(F_SEMI, 17, title, m.w - 84 - 90, tcut, sizeof tcut);
    text_ls(F_SEMI, 17, m.x + 84, m.y + 15, T.text, tcut, -0.2f);
    int view = fview[w->id & 63];
    rect_t seg = R(m.x + m.w - 14 - 64, m.y + 12, 64, 28);
    fill_rrect(seg.x, seg.y, seg.w, seg.h, 8, T.hairline_soft);
    fill_rrect(seg.x + 2 + view * 30, seg.y + 2, 30, 24, 6, P.theme ? HEX(0xffffff) : with_alpha(HEX(0xffffff), 0.16f));
    icon("grid", seg.x + 8, seg.y + 7, 14, 1.8f, view ? T.muted : T.text);
    icon("list", seg.x + 8 + 30, seg.y + 7, 14, 1.8f, view ? T.text : T.muted);
    line_h(m.x, m.y + FTOOL, m.w, with_alpha(T.hairline_soft, 0.6f));
    // the path bar at the foot, with how many things there are
    float py0 = m.y + m.h - FPATH;
    line_h(m.x, (int)py0, m.w, with_alpha(T.hairline_soft, 0.6f));
    crumbs(w, m.x + 14, py0, 1, 0, 0, NULL, 0);
    char cnt[48];
    int pk = -1;
    for (int i = 0; i < nents; i++) if (w->pick[0] && !strcmp(w->pick, ents[i].n)) pk = i;
    if (pk >= 0 && !ents[pk].dir) { char z[24]; fmt_size(ents[pk].size, z, sizeof z); snprintf(cnt, sizeof cnt, "1 of %d, %s", nents, z); }
    else snprintf(cnt, sizeof cnt, "%d item%s", nents, nents == 1 ? "" : "s");
    text_r(F_REG, 12, m.x + m.w - 16, py0 + 7, T.muted, cnt);
    float gy = m.y + 58, gbot = py0 - 4;
    clip_push(R(m.x, m.y + FTOOL + 1, m.w, (int)(py0 - m.y - FTOOL - 1)));
    if (!nents) {
        folder_art(m.x + m.w / 2.f - 28, gy + 40, 56);
        text_c(F_MED, 14, m.x + m.w / 2.f, gy + 104, T.text, "This folder is empty");
        text_c(F_REG, 12.5f, m.x + m.w / 2.f, gy + 124, T.muted, "Drag files here to copy them in");
    }
    int cols = view ? 1 : finder_cols(m);
    float cw = view ? m.w - 24 : (m.w - 36 - 6 * (cols - 1)) / (float)cols, chh = view ? FROW : 124;
    if (view) {
        // the list's heading
        text(F_SEMI, 11.5f, m.x + 20 + 30, gy - 2, T.muted, "Name");
        text(F_SEMI, 11.5f, m.x + m.w - 200, gy - 2, T.muted, "Kind");
        text_r(F_SEMI, 11.5f, m.x + m.w - 24, gy - 2, T.muted, "Size");
        gy += 20;
    }
    int rows_fit = (int)((gbot - gy) / (chh + (view ? 0 : 6)));
    if (rows_fit < 1) rows_fit = 1;
    int total_rows = (nents + cols - 1) / cols;
    if (w->scroll > total_rows - 1) w->scroll = 0;
    for (int i = w->scroll * cols; i < nents; i++) {
        int c = i % cols, r = i / cols - w->scroll;
        if (r >= rows_fit + 1) break;
        float ix = view ? m.x + 12 : m.x + 18 + c * (cw + 6), iy = gy + r * (chh + (view ? 0 : 6));
        fent_t* f = &ents[i];
        int on = !strcmp(w->pick, f->n);
        rect_t cr = R((int)ix, (int)iy, (int)cw, (int)chh);
        int tgt = fdrag.on && f->dir && in_rect(cr, mouse_x, mouse_y);
        float rr = view ? 7 : 12;
        if (view && !on && !tgt && (i & 1)) fill_rrect(ix, iy, cw, chh, rr, with_alpha(T.hairline_soft, 0.35f));
        if (tgt) { fill_rrect(ix, iy, cw, chh, rr, T.accent_soft); stroke_rrect(ix + 1, iy + 1, cw - 2, chh - 2, rr - 1, 2, T.accent); }
        else if (on) { if (view) fill_rrect(ix, iy, cw, chh, rr, T.accent); else fill_rrect(ix + cw / 2 - 36, iy + 4, 72, 60, 10, T.hairline_soft); }
        else if (in_rect(cr, mouse_x, mouse_y)) fill_rrect(ix, iy, cw, chh, rr, T.hairline_soft);
        if (view) {
            col_t tc = on ? HEX(0xffffff) : T.text, mc = on ? with_alpha(HEX(0xffffff), 0.8f) : T.muted;
            file_art(f, ix + 20, iy + 5, 20);
            char cut[128];
            text_fit(F_REG, 13, f->n, m.w - 200 - (ix + 40) - 12 + m.x, cut, sizeof cut);
            text(F_REG, 13, ix + 38, iy + 7, tc, cut);
            char tag[8]; col_t tcol; file_tag(f, tag, sizeof tag, &tcol);
            char kd[32];
            if (f->dir) snprintf(kd, sizeof kd, "Folder");
            else if (!strcmp(kind_of(f), "image")) snprintf(kd, sizeof kd, "%s image", tag[0] ? tag : "");
            else if (!strcmp(kind_of(f), "music")) snprintf(kd, sizeof kd, "%s audio", tag[0] ? tag : "");
            else snprintf(kd, sizeof kd, "%s%s", tag[0] ? tag : "Document", tag[0] ? " file" : "");
            text(F_REG, 12.5f, m.x + m.w - 200, iy + 8, mc, kd);
            char sz[24];
            if (f->dir) snprintf(sz, sizeof sz, "--"); else fmt_size(f->size, sz, sizeof sz);
            text_r(F_REG, 12.5f, m.x + m.w - 24, iy + 8, mc, sz);
            continue;
        }
        file_art(f, ix + cw / 2, iy + 12, 50);
        char lines[2][128];
        int nl = text_wrap(F_REG, 12.5f, f->n, cw - 12, lines, 2);
        for (int l = 0; l < nl; l++) {
            char cut[128];
            text_fit(F_REG, 12.5f, lines[l], cw - 12, cut, sizeof cut);
            float lw = text_w(F_REG, 12.5f, cut);
            if (on) fill_rrect(ix + cw / 2 - lw / 2 - 5, iy + 66 + l * 15, lw + 10, 16, 5, T.accent);
            text_c(F_REG, 12.5f, ix + cw / 2, iy + 66 + l * 15, on ? HEX(0xffffff) : T.text, cut);
        }
        if (!f->dir) {
            char sz[24];
            fmt_size(f->size, sz, sizeof sz);
            text_c(F_REG, 11, ix + cw / 2, iy + 66 + nl * 15 + 4, T.muted, sz);
        }
    }
    clip_pop();
    // a file dragged over the window: it would be copied here
    if (fdrag.on && in_rect(m, mouse_x, mouse_y)) {
        int over_dir = finder_grid_at(w, b, mouse_x, mouse_y);
        if (over_dir < 0 || !ents[over_dir].dir) stroke_rrect(m.x + 4, m.y + 4, m.w - 8, m.h - 8, 10, 2, T.accent);
    }
    // more than fits: a scroll bar to click
    if (total_rows > rows_fit) {
        float th = gbot - gy - 8, k = (float)rows_fit / total_rows;
        float kh = th * k, ky = gy + th * (float)w->scroll / total_rows;
        fill_rrect(m.x + m.w - 8, ky, 4, kh, 2, T.hairline);
    }
    // a quick look at the picked file
    if (w->look) {
        fill_rect(m, RGBA(0, 0, 0, 71));
        float lw = m.w - 40 < 420 ? m.w - 40 : 420, lhh = m.h - 40 < 380 ? m.h - 40 : 380;
        float lx = m.x + (m.w - lw) / 2, ly = m.y + (m.h - lhh) / 2;
        shadow(lx, ly, lw, lhh, 14, 24, 60, -16, RGBA(0, 0, 0, 153));
        card(lx, ly, lw, lhh);
        text(F_SEMI, 13.5f, lx + 16, ly + 14, T.text, w->pick);
        icon("x", lx + lw - 10 - 22, ly + 13, 14, 2, T.muted);
        line_h((int)lx, (int)ly + 44, (int)lw, with_alpha(T.hairline_soft, 0.6f));
        clip_push(R((int)lx, (int)ly + 45, (int)lw, (int)lhh - 45));
        if (w->lookimg) {
            int pw = plutovg_surface_get_width(w->lookimg), ph = plutovg_surface_get_height(w->lookimg);
            float k = (lw) / pw < (lhh - 45) / ph ? lw / pw : (lhh - 45) / ph;
            draw_scaled(w->lookimg, lx + (lw - pw * k) / 2, ly + 45 + (lhh - 45 - ph * k) / 2, pw * k, ph * k, 0);
        } else {
            float yy = ly + 45 + 16;
            const char* p = w->lookbuf;
            while (*p && yy < ly + lhh - 16) {
                char ln[200];
                int n = 0;
                while (*p && *p != '\n' && n < 199) ln[n++] = *p++;
                ln[n] = 0;
                if (*p == '\n') p++;
                char cut[200];
                text_fit(F_MONO, 12.5f, ln, lw - 32, cut, sizeof cut);
                text(F_MONO, 12.5f, lx + 16, yy, T.text, cut);
                yy += 12.5f * 1.6f;
            }
        }
        clip_pop();
    }
    clip_pop();
}

static void finder_open_file(win_t* w, fent_t* f) {
    char p[512];
    snprintf(p, sizeof p, "%s%s%s", w->path, strcmp(w->path, "/") ? "/" : "", f->n);
    if (!strcmp(kind_of(f),"music")) { open_app(A_MUSIC); player_file(p); return; }
    if (!strcmp(kind_of(f),"image")) { open_app(A_PHOTOS); photos_open(p); return; }
    w->look = 1;
    if (w->lookimg) { plutovg_surface_destroy(w->lookimg); w->lookimg = NULL; }
    w->lookbuf[0] = 0;
    char sz[24];
    fmt_size(f->size, sz, sizeof sz);
    FILE* fp = fopen(p, "rb");
    int n = 0, text_like = 1;
    if (fp) {
        n = (int)fread(w->lookbuf, 1, sizeof w->lookbuf - 1, fp);
        fclose(fp);
        for (int i = 0; i < n; i++) {
            unsigned char c = (unsigned char)w->lookbuf[i];
            if (c == 0 || (c < 32 && c != '\n' && c != '\r' && c != '\t')) { text_like = 0; break; }
            if (c == '\r' || c == '\t') w->lookbuf[i] = ' ';
        }
    } else text_like = 0;
    if (!text_like || !n) snprintf(w->lookbuf, sizeof w->lookbuf, "%s\n%s\n\nNo preview for this file type.", f->n, sz);
    else w->lookbuf[n] = 0;
}

static int finder_open_pend = -1, finder_open_win = -1;
static int finder_grid_at(win_t* w, rect_t b, int x, int y) {
    rect_t m = R(b.x + 189, b.y, b.w - 189, b.h);
    int view = fview[w->id & 63];
    if (y < m.y + FTOOL || y >= m.y + m.h - FPATH) return -1;
    if (view) {
        float gy = m.y + 58 + 20;
        if (y < gy) return -1;
        int i = w->scroll + (int)((y - gy) / FROW);
        return i < nents ? i : -1;
    }
    int cols = finder_cols(m);
    float gy = m.y + 58, cw = (m.w - 36 - 6 * (cols - 1)) / (float)cols, chh = 124;
    for (int i = w->scroll * cols; i < nents; i++) {
        int c = i % cols, r = i / cols - w->scroll;
        float ix = m.x + 18 + c * (cw + 6), iy = gy + r * (chh + 6);
        if (iy > m.y + m.h) break;
        if (in_rect(R((int)ix, (int)iy, (int)cw, (int)chh), x, y)) return i;
    }
    return -1;
}
static int finder_click(win_t* w, rect_t b, int x, int y, int down) {
    if (!down) {
        // a second click opens, when the press did not turn into a drag
        int i = finder_open_pend;
        finder_open_pend = -1;
        if (i >= 0 && finder_open_win == w->id && i < nents && !fdrag.moved && !strcmp(w->pick, ents[i].n)) {
            fent_t* f = &ents[i];
            if (f->dir) {
                size_t l = strlen(w->path);
                snprintf(w->path + l, sizeof w->path - l, "%s%s", strcmp(w->path, "/") ? "/" : "", f->n);
                w->pick[0] = 0; w->scroll = 0; ffwd[w->id & 15][0] = 0;
            } else finder_open_file(w, f);
            return 1;
        }
        return 0;
    }
    rect_t m = R(b.x + 189, b.y, b.w - 189, b.h);
    if (w->look) {
        w->look = 0;
        if (w->lookimg) { plutovg_surface_destroy(w->lookimg); w->lookimg = NULL; }
        return 1;
    }
    if (x < b.x + 188) {
        float yy = b.y + 10;
        for (int i = 0; i < NPLACES; i++) {
            if (PLACES[i].h) { yy += 30; continue; }
            if (y >= yy && y < yy + 30) { finder_go(w, PLACES[i].path); return 1; }
            yy += 32;
        }
        return 1;
    }
    if (in_rect(R(m.x + 14, m.y + 12, 28, 28), x, y)) return finder_back(w) || 1;
    if (in_rect(R(m.x + 44, m.y + 12, 28, 28), x, y)) return finder_fwd(w) || 1;
    if (in_rect(R(m.x + m.w - 14 - 64, m.y + 12, 64, 28), x, y)) {
        fview[w->id & 63] = x >= m.x + m.w - 14 - 32; w->scroll = 0; return 1;
    }
    if (y < m.y + FTOOL) return 1;
    if (y >= m.y + m.h - FPATH) {
        char to[256];
        if (crumbs(w, m.x + 14, m.y + m.h - FPATH, 0, x, y, to, sizeof to) && strcmp(to, w->path)) {
            snprintf(ffwd[w->id & 15], sizeof ffwd[0], "%s", w->path);
            snprintf(w->path, sizeof w->path, "%s", to); w->pick[0] = 0; w->scroll = 0;
        }
        return 1;
    }
    finder_load(w);
    int view = fview[w->id & 63];
    int cols = view ? 1 : finder_cols(m);
    float gy = m.y + 58 + (view ? 20 : 0), chh = view ? FROW : 124, gbot = m.y + m.h - FPATH - 4;
    int rows_fit = (int)((gbot - gy) / (chh + (view ? 0 : 6))), total_rows = (nents + cols - 1) / cols;
    if (rows_fit < 1) rows_fit = 1;
    if (total_rows > rows_fit && x >= m.x + m.w - 14) {
        if (y > m.y + m.h / 2) { if (w->scroll + rows_fit < total_rows) w->scroll++; } else if (w->scroll) w->scroll--;
        return 1;
    }
    int i = finder_grid_at(w, b, x, y);
    if (i >= 0) {
        fent_t* f = &ents[i];
        char p[512];
        snprintf(p, sizeof p, "%s%s%s", w->path, strcmp(w->path, "/") ? "/" : "", f->n);
        file_drag_arm(0, -1, p, f->dir, x, y);   // it may become a drag (stage 78)
        if (!strcmp(w->pick, f->n)) { finder_open_pend = i; finder_open_win = w->id; }
        else snprintf(w->pick, sizeof w->pick, "%s", f->n);
        return 1;
    }
    w->pick[0] = 0;
    return 1;
}

// The Settings image picker browses the same disk as File Explorer.
static int wall_rows(rect_t b) { int n = (b.h - 140) / 30; return n < 1 ? 1 : n; }
static int wall_visible(const fent_t* f) { return f->dir || !strcmp(kind_of(f), "image"); }
static int wall_count(void) {
    int n = 0;
    for (int i = 0; i < nents; i++) if (wall_visible(&ents[i])) n++;
    return n;
}
static fent_t* wall_entry(int index) {
    for (int i = 0; i < nents; i++) if (wall_visible(&ents[i]) && index-- == 0) return &ents[i];
    return NULL;
}
static int wall_join(win_t* w, const char* name, char* out, size_t cap) {
    int n = snprintf(out, cap, "%s%s%s", w->path, strcmp(w->path, "/") ? "/" : "", name);
    return n >= 0 && (size_t)n < cap;
}
static void wall_picker_clear(win_t* w) {
    if (w->lookimg) plutovg_surface_destroy(w->lookimg);
    w->lookimg = NULL; w->pick[0] = 0; w->look = 0;
}
// Only the bundled collection is cached. Loading one tile per pass keeps
// the pointer and the rest of the desktop live while reading from AHCI.
static const char* const gallery_files[] = {
    "/WALLS/PROX01.JPG", "/WALLS/PROX02.JPG", "/WALLS/PROX03.JPG", "/WALLS/PROX04.JPG",
    "/WALLS/PROX05.JPG", "/WALLS/PROX06.JPG", "/WALLS/PROX07.JPG", "/WALLS/PROX08.JPG",
    "/WALLS/PROX09.JPG", "/WALLS/PROX10.JPG", "/WALLS/AURORA.PNG", "/WALLS/DUNES.PNG",
    "/WALLS/NATIVE.JPG", "/WALLS/PEAKS.JPG",
    "/CAMERA/20250809_200127.jpg", "/CAMERA/20250809_201851.jpg",
    "/CAMERA/20250809_201855.jpg", "/CAMERA/20250811_205733.jpg",
    "/CAMERA/20250811_205929.jpg", "/CAMERA/20250811_210444.jpg"
};
enum { GALLERY_N = sizeof gallery_files / sizeof *gallery_files, CAMERA = GALLERY_N-6, GRID_N = CAMERA-2 };
static plutovg_surface_t* thumbs[GALLERY_N];
static float crop[GALLERY_N];
static int loaded, camera_ready, camera_started, camera_shown, camera_present;
const char* gallery_path(int i) {
    return (unsigned)i < GALLERY_N ? gallery_files[i] : NULL;
}

static rect_t gallery_tile(rect_t b,int i) {
    if (i >= CAMERA) {
        int dw=(b.w-28)/3, dh=(b.h-114)/2;
        int width=dw-14, height=dh-30;
        if (width*5 > height*8) width=height*8/5;
        else height=width*5/8;
        return R(b.x+14+dw*((i-CAMERA)%3)+(dw-width)/2,
                 b.y+58+dh*((i-CAMERA)/3)+(dh-height-22)/2,width,height);
    }
    if (i >= GRID_N) {
        int width = b.w >= 620 ? 114 : 48;
        return R(b.x+b.w-110-(CAMERA-i)*(width+8),b.y+10,width,34);
    }
    int dw=(b.w-28)/4, dh=(b.h-114)/3;
    int width=dw-14, height=dh-30;
    if (width*5 > height*8) width=height*8/5;
    else height=width*5/8;
    return R(b.x+14+dw*(i%4)+(dw-width)/2,b.y+58+dh*(i/4)+(dh-height-22)/2,width,height);
}
static void draw_cover(plutovg_canvas_t* canvas, plutovg_surface_t* s,rect_t r,float radius,float anchor) {
    int w=plutovg_surface_get_width(s),h=plutovg_surface_get_height(s);
    float k=(float)r.w/w > (float)r.h/h ? (float)r.w/w : (float)r.h/h;
    plutovg_matrix_t m;
    plutovg_matrix_init_translate(&m,r.x+(r.w-w*k)/2,r.y+(r.h-h*k)*anchor);
    plutovg_matrix_scale(&m,k,k);
    plutovg_canvas_set_texture(canvas,s,PLUTOVG_TEXTURE_TYPE_PLAIN,1,&m);
    plutovg_canvas_new_path(canvas);
    plutovg_canvas_round_rect(canvas,r.x,r.y,r.w,r.h,radius,radius);
    plutovg_canvas_fill(canvas);
}
static void gallery_load(int i) {
    plutovg_surface_t* pic=wall_image_decode(gallery_path(i),1);
    if (pic) {
        crop[i]=lock_crop(pic);
        int pw=plutovg_surface_get_width(pic),ph=plutovg_surface_get_height(pic);
        int tw=i>=CAMERA ? 268 : i>=GRID_N ? 40 : 200,th=tw*ph/pw;
        if (th>360) { th=360; tw=th*pw/ph; }
        thumbs[i]=plutovg_surface_create(tw,th);
        if (thumbs[i]) {
            wall_resample(thumbs[i],R(0,0,tw,th),pic,.5f);
        }
        plutovg_surface_destroy(pic);
    }
}
// Large baseline JPEGs still need an entropy pass. Do it once off the UI
// thread, publishing each completed tile in filename order.
static void* camera_previews(void* unused) {
    (void)unused;
    for (int i=CAMERA;i<GALLERY_N;i++) {
        gallery_load(i);
        __atomic_store_n(&camera_ready,i-CAMERA+1,__ATOMIC_RELEASE);
    }
    return NULL;
}
int gallery_step(win_t* w) {
    if (w->camera) {
        if (!camera_started) {
            pthread_t t;
            camera_started=1;
            if (pthread_create(&t,NULL,camera_previews,NULL)) camera_previews(NULL);
            else pthread_detach(t);
        }
        int ready=__atomic_load_n(&camera_ready,__ATOMIC_ACQUIRE);
        while (camera_shown<ready) damage(gallery_tile(win_body(w),CAMERA+camera_shown++));
        return ready<GALLERY_N-CAMERA;
    }
    if (loaded>=CAMERA) return 0;
    int i=(loaded++ + GRID_N)%CAMERA;
    gallery_load(i);
    damage(gallery_tile(win_body(w),i));
    return loaded<CAMERA;
}
static void gallery_draw(win_t* w,rect_t b) {
    fill_rect(b,T.surface);
    if (b.w>480) text_ls(F_SEMI,21,b.x+20,b.y+15,T.text,w->camera?"london579130":"Wallpapers",-.4f);
    rect_t h;
    if (camera_present) button_soft(b.x+(b.w>480?190:12),b.y+13,w->camera?"Library":"Camera",&h);
    if (!w->camera) for (int i=GRID_N;i<CAMERA;i++) {
        rect_t tile=gallery_tile(b,i);
        int selected=w->scroll==i;
        fill_rrect(tile.x,tile.y,tile.w,tile.h,12,selected?T.accent_soft:T.surface2);
        if (selected) stroke_rrect(tile.x,tile.y,tile.w,tile.h,12,1.5f,T.accent);
        if (thumbs[i]) draw_cover(cv,thumbs[i],R(tile.x+5,tile.y+5,38,24),7,crop[i]);
        if (tile.w>48) text(F_MED,13,tile.x+51,tile.y+9,selected?T.accent:T.text,i==GRID_N?"Original":"Peaks");
    }
    button_soft(b.x+b.w-105,b.y+13,"Browse...", &h);
    for (int i=w->camera?CAMERA:0;i<(w->camera?GALLERY_N:GRID_N);i++) {
        rect_t r=gallery_tile(b,i);
        int on=w->scroll==i;
        if (r.h<12) continue;
        if (on) stroke_rrect(r.x-3,r.y-3,r.w+6,r.h+6,12,2.5f,T.accent);
        fill_rrect(r.x,r.y,r.w,r.h,9,T.surface2);
        if (i>=CAMERA && i-CAMERA>=camera_shown) {
            text_c(F_REG,12,r.x+r.w/2,r.y+r.h/2-6,T.muted,"Loading...");
        } else if (thumbs[i]) {
            draw_cover(cv,thumbs[i],r,9,crop[i]);
            if (w->look) {
                fill_rrect(r.x,r.y,r.w,r.h,9,RGBA(0,0,0,145));
                float pw=plutovg_surface_get_width(thumbs[i]),ph=plutovg_surface_get_height(thumbs[i]);
                float k=r.w/pw < r.h/ph ? r.w/pw : r.h/ph;
                draw_scaled(thumbs[i],r.x+(r.w-pw*k)/2,r.y+(r.h-ph*k)/2,pw*k,ph*k,2);
            }
        }
        char title[28];
        if (i>=CAMERA) snprintf(title,sizeof title,"%s",gallery_path(i)+8);
        else if (i<10) snprintf(title,sizeof title,"Proxima %02d",i+1);
        else strcpy(title,i==10 ? "Aurora" : "Dunes");
        if (r.w>=74) {
            char label[40]; text_fit(F_MED,12,title,r.w,label,sizeof label);
            text_c(F_MED,12,r.x+r.w/2,r.y+r.h+6,on?T.accent:T.text,label);
        }
    }
    int fy=b.y+b.h-43;
    line_h(b.x+18,fy-14,b.w-36,T.hairline_soft);
    for(int i=0;i<2;i++) {
        int x=b.x+18+54*i;
        fill_rrect(x,fy,50,28,8,w->look==i?T.accent:T.surface2);
        text_c(F_MED,13,x+25,fy+6,w->look==i?HEX(0xffffff):T.text,i?"Fit":"Auto");
    }
    if (w->pick[0] && b.w>=480) text(F_MED,12,b.x+139,fy+6,T.muted,"Cannot open image");
    else if (b.w>=590) text(F_REG,12,b.x+139,fy+6,T.muted,"Lock screen adjusts automatically");
    button_soft(b.x+b.w-150,fy,"Cancel",&h);
    button_primary(b.x+b.w-78,fy,28,"Apply",NULL,&h,1);
}
static int gallery_click(win_t* w,rect_t b,int x,int y) {
    if (camera_present && in_rect(R(b.x+(b.w>480?190:12),b.y+10,85,36),x,y)) {
        w->camera=!w->camera;
        int active = P.gallery-1;
        w->scroll=w->camera?GALLERY_DEFAULT-1:GRID_N;
        if (active>=0 && active<GALLERY_N && (active>=CAMERA)==w->camera) w->scroll=active;
        w->pick[0]=0; w->look=w->scroll==active && P.wall_fit; return 1;
    }
    if (in_rect(R(b.x+b.w-108,b.y+9,100,37),x,y)) {
        wall_picker_clear(w); w->sub=1; w->scroll=0; strcpy(w->path,"/"); return 1;
    }
    int fy=b.y+b.h-43;
    if (y>=fy && y<fy+32) {
        if (x>=b.x+b.w-82) {
            plutovg_surface_t* pic=wall_image_load(gallery_path(w->scroll));
            if (!pic) { strcpy(w->pick,"error"); return 1; }
            P.wall=0; P.gallery=w->scroll+1; P.wall_fit=w->look;
            wall_apply(pic);
            plutovg_surface_destroy(pic);
            prefs_save();
            w->sub=0; wall_picker_clear(w); damage_all();
        } else if (x>=b.x+b.w-154) { w->sub=0; wall_picker_clear(w); }
        else if (x>=b.x+18 && x<b.x+122) w->look=x>=b.x+70;
        return 1;
    }
    for (int i=w->camera?CAMERA:0;i<(w->camera?GALLERY_N:CAMERA);i++) {
        rect_t r=gallery_tile(b,i);
        if (in_rect(R(r.x,r.y,r.w,r.h+(i>=GRID_N && i<CAMERA ? 0 : 20)),x,y)) {
            w->pick[0]=0; w->scroll=i; w->look=0;
            return 1;
        }
    }
    return 1;
}

static void wall_picker_draw(win_t* w, rect_t b) {
    finder_load(w);
    fill_rect(b, T.surface);
    text_ls(F_SEMI, 22, b.x + 18, b.y + 14, T.text, "Choose wallpaper", -0.4f);
    rect_t up;
    button_soft(b.x + 18, b.y + 45, "Up", &up);
    char path[256]; text_fit(F_REG, 13, w->path, b.w - 90, path, sizeof path);
    text(F_REG, 13, b.x + 75, b.y + 51, T.muted, path);
    int split = b.x + b.w * 3 / 5, rows = wall_rows(b), count = wall_count();
    if (w->scroll < 0 || w->scroll * rows >= count) w->scroll = 0;
    int top = b.y + 82;
    for (int r = 0; r < rows; r++) {
        fent_t* f = wall_entry(w->scroll * rows + r);
        if (!f) break;
        int y = top + r * 30, on = !strcmp(w->pick, f->n);
        if (on) fill_rrect(b.x + 12, y, split - b.x - 18, 28, 6, T.accent_soft);
        icon(f->dir ? "folder-sm" : "image", b.x + 20, y + 6, 16, 2, f->dir ? T.accent : T.muted);
        char label[96]; text_fit(F_REG, 13, f->n, split - b.x - 56, label, sizeof label);
        text(F_REG, 13, b.x + 44, y + 5, T.text, label);
    }
    if (!count) text(F_REG, 13, b.x + 20, top + 8, T.muted, "No folders or images here");
    line_v(split, top, b.h - 140, T.hairline);
    if (w->lookimg && split + 20 < b.x + b.w - 12) {
        int pw = plutovg_surface_get_width(w->lookimg), ph = plutovg_surface_get_height(w->lookimg);
        float aw = b.x + b.w - split - 28, ah = b.h - 154;
        float k = aw / pw < ah / ph ? aw / pw : ah / ph;
        draw_scaled(w->lookimg, split + 14 + (aw - pw * k) / 2, top + (ah - ph * k) / 2, pw * k, ph * k, 8);
    } else text(F_REG, 12.5f, split + 14, top + 8, T.muted, "Select an image");
    int fy = b.y + b.h - 42;
    rect_t h;
    button_soft(b.x + 18, fy, "Prev", &h);
    button_soft(b.x + 78, fy, "Next", &h);
    button_soft(b.x + b.w - 150, fy, "Cancel", &h);
    button_primary(b.x + b.w - 78, fy, 28, "Apply", NULL, &h, w->lookimg ? 1 : 0.45f);
    if (w->look) text(F_REG, 11, b.x + 18, fy - 18, T.muted, "Cannot read or save image (maximum 24 MB).");
}
static int wall_picker_click(win_t* w, rect_t b, int x, int y) {
    finder_load(w);
    int fy = b.y + b.h - 42, rows = wall_rows(b);
    if (y >= fy && y < fy + 32) {
        if (x >= b.x + b.w - 82) {
            if (w->lookimg) {
                char path[512];
                if (wall_join(w, w->pick, path, sizeof path) && wall_select(path, w->lookimg)) {
                    prefs_save(); wall_picker_clear(w); w->sub = 0; damage_all();
                } else w->look = 1;
            }
        } else if (x >= b.x + b.w - 154) { wall_picker_clear(w); w->sub = 0; }
        else if (x >= b.x + 76 && x < b.x + 140) { if ((w->scroll + 1) * rows < wall_count()) w->scroll++; }
        else if (x < b.x + 76 && w->scroll > 0) w->scroll--;
        return 1;
    }
    if (in_rect(R(b.x + 14, b.y + 40, 58, 34), x, y)) {
        char* p = strrchr(w->path, '/');
        if (p == w->path) w->path[1] = 0; else if (p) *p = 0;
        wall_picker_clear(w); w->scroll = 0; return 1;
    }
    if (x < b.x + b.w * 3 / 5 && y >= b.y + 82 && y < b.y + 82 + rows * 30) {
        fent_t* f = wall_entry(w->scroll * rows + (y - b.y - 82) / 30);
        if (!f) return 1;
        char path[512];
        if (!wall_join(w, f->n, path, sizeof path)) { w->look = 1; return 1; }
        wall_picker_clear(w);
        if (f->dir) {
            if (strlen(path) >= sizeof w->path) { w->look = 1; return 1; }
            strcpy(w->path, path); w->scroll = 0;
        } else {
            snprintf(w->pick, sizeof w->pick, "%s", f->n);
            w->lookimg = wall_image_load(path);
            if (!w->lookimg) w->look = 1;
        }
    }
    return 1;
}

// --- System Monitor --------------------------------------------------------------------------
static px_desk_proc_t procs[32];
static int nprocs;

static void stat_card(float x, float y, float w, const char* label, const char* val, const char* sub, const float* hist, col_t c) {
    card(x, y, w, 16 + 24 + 6 + 64 + 18 + 16);
    text(F_SEMI, 13, x + 16, y + 18, T.text, label);
    text_r(F_SEMI, 20, x + w - 16, y + 13, c, val);
    spark(R((int)x + 16, (int)y + 16 + 24 + 6, (int)w - 32, 64), hist, 40, c);
    text(F_REG, 12, x + 16, y + 16 + 24 + 6 + 64 + 2, T.muted, sub);
}

static void monitor_draw(win_t* w, rect_t b) {
    (void)w;
    fill_rect(b, T.surface);
    float pad = 20, cw = (b.w - 2 * pad - 24) / 3.f, y = b.y + pad;
    char v[32], s[48];
    snprintf(v, sizeof v, "%d%%", (int)cpu_hist_pub[39]);
    snprintf(s, sizeof s, "%u of %u cores online", si.online, si.cpus);
    stat_card(b.x + pad, y, cw, "CPU", v, s, cpu_hist_pub, HEX(0x34d27b));
    uint64_t used = si.mem_total - si.mem_free;
    fmt_size(used, v, sizeof v);
    char t2[24];
    fmt_size(si.mem_total, t2, sizeof t2);
    snprintf(s, sizeof s, "of %s", t2);
    stat_card(b.x + pad + cw + 12, y, cw, "Memory", v, s, mem_hist, T.accent);
    fmt_size(si.disk_total, t2, sizeof t2);
    if (si.disk_total && si.disk_free) {
        fmt_size(si.disk_total - si.disk_free, v, sizeof v);
        snprintf(s, sizeof s, "of %s used", t2);
    } else if (si.disk_total) {
        // the kernel counts the free space only when something asks (df)
        snprintf(v, sizeof v, "%s", t2);
        snprintf(s, sizeof s, "disk size");
    } else { snprintf(v, sizeof v, "\xE2\x80\x94"); snprintf(s, sizeof s, "no disk"); }
    stat_card(b.x + pad + 2 * (cw + 12), y, cw, "Disk", v, s, disk_hist, HEX(0xff7a59));
    float tw = b.w - 2 * pad, ky = y + 16 + 24 + 6 + 64 + 18 + 16 + 12;
    nprocs = sys_procs(procs, 32);
    // the cores, and what runs on each now (stage 80)
    unsigned nc = si.cpus ? si.cpus : 1;
    if (nc > 16) nc = 16;
    float kh = 62;
    card(b.x + pad, ky, tw, kh);
    text(F_SEMI, 13, b.x + pad + 16, ky + 12, T.text, "Cores");
    char fr[48];
    snprintf(fr, sizeof fr, "desktop frame %u ms", frame_us / 1000);
    text_r(F_REG, 11.5f, b.x + pad + tw - 16, ky + 13, T.faint, fr);
    float gx = b.x + pad + 16, gw = (tw - 32 - 6 * (nc - 1)) / (float)nc;
    for (unsigned c = 0; c < nc; c++) {
        const char* on = NULL;
        for (int i = 0; i < nprocs; i++) if (procs[i].state == 1 && procs[i].cpu == (int)c) on = procs[i].name;
        int up = c < si.online;
        float tx = gx + c * (gw + 6);
        col_t bg = !up ? with_alpha(T.hairline_soft, 0.5f) : on ? with_alpha(HEX(0x34d27b), 0.18f) : with_alpha(T.hairline_soft, 0.8f);
        fill_rrect(tx, ky + 34, gw, 18, 5, bg);
        fill_circle(tx + 9, ky + 43, 3, !up ? T.faint : on ? HEX(0x34d27b) : T.muted);
        char lab[40], cut[40];
        snprintf(lab, sizeof lab, "%u  %s", c, !up ? "off" : on ? on : "idle");
        text_fit(F_REG, 11, lab, gw - 20, cut, sizeof cut);
        text(F_REG, 11, tx + 17, ky + 36, on ? T.text : T.muted, cut);
    }
    float ty = ky + kh + 12;
    int fit = (int)((b.y + b.h - pad - ty - 37) / 34);
    if (fit < 1) fit = 1;
    int rows = nprocs < fit ? nprocs : fit;
    float th = b.y + b.h - pad - ty;
    if (th < 37 + rows * 34) th = 37 + rows * 34;
    card(b.x + pad, ty, tw, th);
    float cx[4] = { b.x + pad + 16, b.x + pad + 16 + (tw - 32) * 0.38f, b.x + pad + 16 + (tw - 32) * 0.52f, b.x + pad + tw - 16 };
    text(F_SEMI, 12, cx[0], ty + 11, T.muted, "Process");
    text(F_SEMI, 12, cx[1], ty + 11, T.muted, "PID");
    text(F_SEMI, 12, cx[2], ty + 11, T.muted, "State");
    text_r(F_SEMI, 12, cx[3], ty + 11, T.muted, "CPU");
    line_h((int)(b.x + pad), (int)ty + 36, (int)tw, with_alpha(T.hairline_soft, 0.6f));
    for (int i = 0; i < rows; i++) {
        float ry = ty + 37 + i * 34;
        if (i) line_h((int)(b.x + pad + 16), (int)ry, (int)tw - 32, with_alpha(T.hairline_soft, 0.45f));
        char n[20], pid[12], st[24], cpu[12];
        snprintf(n, sizeof n, "%s", procs[i].name);
        snprintf(pid, sizeof pid, "%d", procs[i].pid);
        int run = procs[i].cpu >= 0 && procs[i].state == 1;
        if (run) snprintf(st, sizeof st, "on core %d", procs[i].cpu); else snprintf(st, sizeof st, procs[i].state == 2 ? "sleeping" : "ready");
        snprintf(cpu, sizeof cpu, "%u%%", procs[i].usage);
        // a letter tile for the program
        uint32_t hsh = 2166136261u;
        for (const char* q = n; *q; q++) hsh = (hsh ^ (unsigned char)*q) * 16777619u;
        static const uint32_t pal[] = { 0x3a8dff, 0x34c77b, 0xff7a59, 0x8a63ff, 0xf0a23a, 0x36c6d3, 0xff4f7b };
        col_t pc = HEX(pal[hsh % 7]);
        fill_rrect(cx[0], ry + 7, 20, 20, 6, with_alpha(pc, 0.22f));
        char l1[2] = { (char)((n[0] >= 'a' && n[0] <= 'z') ? n[0] - 32 : n[0]), 0 };
        text_c(F_BOLD, 11, cx[0] + 10, ry + 10, pc, l1);
        text(F_MED, 13, cx[0] + 30, ry + 9, T.text, n);
        text_tnum(F_REG, 13, cx[1], ry + 9, T.muted, pid, 0);
        float sw = text_w(F_MED, 11, st) + 14;
        fill_rrect(cx[2], ry + 8, sw, 18, 9, run ? with_alpha(HEX(0x34d27b), 0.18f) : with_alpha(T.hairline_soft, 0.9f));
        text(F_MED, 11, cx[2] + 7, ry + 10, run ? HEX(0x34d27b) : T.muted, st);
        float cwid = text_tnum_w(F_REG, 13, cpu, 0);
        float bw = 60, bx = cx[3] - 36 - bw;
        fill_rrect(bx, ry + 15, bw, 4, 2, with_alpha(T.hairline_soft, 0.9f));
        float u = procs[i].usage > 100 ? 1.f : procs[i].usage / 100.f;
        if (u > 0) fill_rrect(bx, ry + 15, bw * u < 4 ? 4 : bw * u, 4, 2, HEX(0x34d27b));
        text_tnum(F_REG, 13, cx[3] - cwid, ry + 9, T.text, cpu, 0);
    }
}

static void monitor_tick(void) {
    memmove(mem_hist, mem_hist + 1, sizeof mem_hist[0] * 39);
    mem_hist[39] = si.mem_total ? 100.f * (si.mem_total - si.mem_free) / si.mem_total : 0;
    memmove(disk_hist, disk_hist + 1, sizeof disk_hist[0] * 39);
    disk_hist[39] = si.disk_total && si.disk_free ? 100.f * (si.disk_total - si.disk_free) / si.disk_total : 0;
}

// --- Settings ----------------------------------------------------------------------------------
static const char* CATS[][2] = {
    { "user", "Account" }, { "clock", "Lock Screen" }, { "sun", "Appearance" },
    { "wifi", "Network" }, { "bell", "Notifications" }, { "cpu", "Compute" },
    { "lock", "Privacy" }, { NULL, "Text & Fonts" }
};
enum { NCATS = sizeof CATS / sizeof CATS[0], FONT_FACE = 90, FONT_SIZE = 92,
       FONT_CONTRAST = 95, FONT_RESET = 96 };
static rect_t set_hits[64];
static int set_hit_act[64], nset_hits;
static void hit(rect_t r, int act) { if (nset_hits < 64) { set_hits[nset_hits] = r; set_hit_act[nset_hits++] = act; } }

// the faces' previews ("9:41" in each), made the first time the page is shown
static uint8_t* fprev[32];
static int fprev_w[32], fprev_h[32];
static void face_preview_draw(int i, float cx, float y, col_t c) {
    if (i < 0 || i >= 32) return;
    if (!fprev[i]) fprev[i] = text_face_mask(LOCK_FACES[i].ttf, LOCK_FACES[i].size * 0.12f, "9:41", &fprev_w[i], &fprev_h[i]);
    if (fprev[i]) mask_draw(fprev[i], fprev_w[i], fprev_h[i], (int)(cx - fprev_w[i] / 2.f), (int)y + (30 - fprev_h[i]) / 2 + 2, c);
}

px_desk_net_t route_info;
static void format_ip(char* buf, size_t cap, uint32_t ip) {
    if (si.net_up && ip) snprintf(buf, cap, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
    else snprintf(buf, cap, "Unavailable");
}

static float set_first_y = -1;   // the page's first row has no line over it (stage 80)
static float set_row(float x, float y, float w, const char* label, const char* desc) {
    if (fabsf(y - set_first_y) > 0.5f) line_h((int)x, (int)y, (int)w, with_alpha(T.hairline_soft, 0.6f));
    text(F_MED, 14.5f, x, y + 14, T.text, label);
    text(F_REG, 12.5f, x, y + 14 + 20, T.muted, desc);
    return y + 14 + 20 + 17 + 14;
}
static void set_value(float rx, float y, const char* v) { text_r(F_REG, 13, rx, y + 22, T.muted, v); }

static void font_settings(rect_t panel) {
    int x = panel.x, y = panel.y, w = panel.w, right = x + w;
    int room = panel.h - 367;
    if (room < 0) room = 0;
    if (room > 130) room = 130;
    int gap = 14 + room / 13, line = 23 + room / 40;
    int inset = w < 400 ? 15 : 20;
    int size = P.read_size == 1 ? 18 : P.read_size == 2 ? 14 : 16;
    rect_t reset;
    const char* defaults = "Restore defaults";
    button_soft(right - text_w(F_MED, 13, defaults) - 32, y - 49, defaults, &reset);
    hit(reset, FONT_RESET);

    // Render the sample through the same live text path as Notes and the desktop.
    int h = 104 + room / 3;
    int heading = 23 + room / 20;
    grad_rrect(x, y, w, h, 15, mix(T.surface, T.accent, P.theme ? .11f : .18f), T.surface, 132);
    hairline_rrect(x, y, w, h, 15, T.hairline);
    int top = y + 12 + room / 16;
    text(F_SEMI, 12.5f, x + inset, top, T.muted, "Friday, January 1");
    text_r(F_MED, 12, right - inset, top, T.muted, "Live preview");
    int title_y = y + (h - heading) / 2 - 5;
    text_ls(F_BOLD, heading, x + inset, title_y, T.text, "오늘의 기록", -.65f);
    text_r(F_SEMI, heading, right - inset, title_y, T.text, "9:41");
    text(F_REG, size, x + inset, y + h - 35 - room / 16, T.text, "한강 산책  ·  A walk by the river");

    y += h + gap;
    text(F_SEMI, 14, x, y, T.text, "System font");
    y += line;
    h = 54 + room / 9;
    for (int i = 0; i < 2; i++) {
        int left = x + i * ((w + 10) / 2);
        int width = i ? right - left : (w - 10) / 2;
        int on = P.ui_face == i;
        fill_rrect(left, y, width, h, 11, on ? T.accent_soft : T.surface);
        stroke_rrect(left + 1, y + 1, width - 2, h - 2, 10, on ? 1.8f : 1, on ? T.accent : T.hairline);
        text(F_SEMI, 14, left + 13, y + h / 2 - 19, T.text, i ? "Noto Sans KR" : "Inter");
        text(F_REG, 11.5f, left + 13, y + h / 2 + 3, T.muted,
             i ? "Hangul and Latin" : "Noto Sans KR for Hangul");
        int cx = left + width - 19, cy = y + h / 2 - 10;
        if (on) {
            fill_circle(cx, cy, 8, T.accent);
            icon("check", cx - 6, cy - 6, 12, 2.8f, HEX(0xffffff));
        } else stroke_circle(cx, cy, 7, 1.2f, T.faint);
        hit(R(left, y, width, h), FONT_FACE + i);
    }

    y += h + gap;
    text(F_SEMI, 14, x, y, T.text, "Notes text size");
    char value[16];
    snprintf(value, sizeof value, "%d px", size);
    text_r(F_MED, 13, right, y, T.muted, value);
    y += line;
    h = 34 + room / 16;
    fill_rrect(x, y, w, h, 10, T.surface2);
    static const char* const labels[] = { "Compact", "Standard", "Large" };
    static const int order[] = { 2, 0, 1 }; // keep the default at zero on disk
    for (int i = 0; i < 3; i++) {
        int left = x + w * i / 3, width = x + w * (i + 1) / 3 - left;
        int on = P.read_size == order[i];
        if (on) {
            fill_rrect(left + 3, y + 3, width - 6, h - 6, 8, P.theme ? T.surface : T.surface3);
            hairline_rrect(left + 3, y + 3, width - 6, h - 6, 8, T.hairline);
        }
        text_c(on ? F_SEMI : F_MED, 13, left + width / 2, y + h / 2 - 8,
               on ? T.text : T.muted, labels[i]);
        hit(R(left, y, width, h), FONT_SIZE + order[i]);
    }

    y += h + gap;
    line_h(x, y, w, T.hairline_soft);
    int mid = y + 32 + room / 13;
    text(F_MED, 14.5f, x, mid - 19, T.text, "High contrast");
    text(F_REG, 12.5f, x, mid + 3, T.muted, "Make labels and body text easier to read.");
    toggle(right - 40, mid - 12, P.high_contrast);
    hit(R(x, y + 1, w, 2 * (mid - y) - 1), FONT_CONTRAST);
}

static void settings_page(win_t* w, rect_t b) {
    float x = b.x + 201 + 26, y = b.y + 26, cw = b.w - 201 - 52, rx = x + cw;
    y += 27 + 20;
    char v[64];
    switch (w->sel) {
    case 0: {
        float ny = set_row(x, y, cw, "Logged in at the console", "Who the console and this desktop run as.");
        set_value(rx, y, si.session[0] ? si.session : si.users ? "Nobody" : "root (no accounts)");
        y = ny;
        snprintf(v, sizeof v, "%u", si.users);
        ny = set_row(x, y, cw, "Accounts on this disk", "Add one in Terminal: useradd NAME");
        set_value(rx, y, v);
        y = ny;
        ny = set_row(x, y, cw, "Password", "Change it in Terminal: passwd");
        y = ny;
        {
            ny = set_row(x, y, cw, "Reduce motion", "Windows, the dock and the lock screen stop moving about.");
            toggle(rx - 40, y + 14, P.motion);
            hit(R((int)rx - 40, (int)y + 14, 40, 24), 82);
            y = ny;
        }
        line_h((int)x, (int)y, (int)cw, with_alpha(T.hairline_soft, 0.6f));
        text(F_MED, 14.5f, x, y + 14, T.text, "Lock screen");
        text(F_REG, 12.5f, x, y + 34, T.muted, si.users ? "Logs the console out; your password opens it again." : "Shows the lock screen.");
        rect_t bh;
        button_soft(rx - text_w(F_MED, 13, "Lock") - 32, y + 15, "Lock", &bh);
        hit(bh, 1);
        break;
    }
    case 1: {   // Lock Screen (stage 71): the clock, its face, the live row, the island
        {
            const char* clk[2] = { "Large", "Compact" };
            float total = 4;
            for (int i = 0; i < 2; i++) total += text_w(F_MED, 13, clk[i]) + 24 + (i ? 2 : 0);
            float ny = set_row(x, y, cw, "Clock size", "The big glass clock, or a small one at the top.");
            rect_t hs[2];
            seg(rx - total, y + 12, clk, 2, P.lockclk, hs);
            hit(hs[0], 80); hit(hs[1], 81);
            y = ny;
        }
        line_h((int)x, (int)y, (int)cw, with_alpha(T.hairline_soft, 0.6f));
        text(F_MED, 14.5f, x, y + 12, T.text, "Clock face");
        y += 12 + 20 + 4;
        {
            int cols = 4;
            float gap = 6, tw = (cw - gap * (cols - 1)) / cols, th = 54;
            for (int i = 0; i < LOCK_NFACES; i++) {
                float tx = x + (i % cols) * (tw + gap), ty = y + (i / cols) * (th + gap);
                int on = P.lockface == i;
                fill_rrect(tx, ty, tw, th, 10, on ? T.accent_soft : T.surface);
                if (on) stroke_rrect(tx + 1, ty + 1, tw - 2, th - 2, 9, 2, T.accent);
                face_preview_draw(i, tx + tw / 2, ty + 3, T.text);
                text_c(F_REG, 10.5f, tx + tw / 2, ty + th - 16, on ? T.text : T.muted, LOCK_FACES[i].name);
                hit(R((int)tx, (int)ty, (int)tw, (int)th), 200 + i);
            }
            y += ((LOCK_NFACES + cols - 1) / cols) * (th + gap) + 4;
        }
        {
            float ny = set_row(x, y, cw, "Live row", "The network, memory, programs and the timer under the clock.");
            toggle(rx - 40, y + 14, P.lockrow);
            hit(R((int)rx - 40, (int)y + 14, 40, 24), 86);
            y = ny;
            const char* io[3] = { "Always", "While live", "Off" };
            float total = 4;
            for (int i = 0; i < 3; i++) total += text_w(F_MED, 13, io[i]) + 24 + (i ? 2 : 0);
            set_row(x, y, cw, "Island", "What is going on, at the top of the screen.");
            rect_t hs[3];
            seg(rx - total, y + 12, io, 3, P.island, hs);
            for (int i = 0; i < 3; i++) hit(hs[i], 87 + i);
        }
        break;
    }
    case 2: {
        text(F_SEMI, 13, x, y, T.muted, "Theme");
        y += 16 + 10;
        float tw = (cw - 14) / 2;
        for (int i = 0; i < 2; i++) {
            float tx = x + i * (tw + 14);
            int on = P.theme == i;
            fill_rrect(tx, y, tw, 112, 14, T.surface);
            stroke_rrect(tx + 1, y + 1, tw - 2, 110, 13, 2, on ? T.accent : T.hairline);
            if (i == 0) grad_rrect(tx + 16, y + 16, tw - 32, 56, 8, HEX(0x2a2a30), HEX(0x141418), 160);
            else grad_rrect(tx + 16, y + 16, tw - 32, 56, 8, HEX(0xdfe6ef), HEX(0xffffff), 160);
            hairline_rrect(tx + 16, y + 16, tw - 32, 56, 8, T.hairline);
            icon(i == 0 ? "moon" : "sun", tx + 16, y + 16 + 56 + 12 + 1, 15, 2, T.text);
            text(F_MED, 14, tx + 16 + 22, y + 16 + 56 + 12, T.text, i == 0 ? "Dark" : "Light");
            hit(R((int)tx, (int)y, (int)tw, 112), 10 + i);
        }
        y += 112 + 26;
        float ny = set_row(x, y, cw, "Accent color", "The design's blue, or teal on Nord greys.");
        {
            const char* pal[2] = { "Blue", "Teal" };
            float total = 4;
            for (int i = 0; i < 2; i++) total += text_w(F_MED, 13, pal[i]) + 24 + (i ? 2 : 0);
            rect_t hs[2];
            seg(rx - total, y + 12, pal, 2, P.palette, hs);
            hit(hs[0], 84); hit(hs[1], 85);
            fill_circle(rx - total - 22, y + 26, 9, T.accent);
        }
        y = ny;
        ny = set_row(x, y, cw, "Reduce transparency", "Use solid surfaces instead of glass.");
        toggle(rx - 40, y + 14, P.tone == 2);
        hit(R((int)rx - 40, (int)y + 14, 40, 24), 12);
        y = ny;
        ny = set_row(x, y, cw, "Wallpaper", "Choose an image or use the gradient.");
        rect_t bh;
        button_soft(rx - text_w(F_MED, 13, "Gradient") - 32, y + 14, "Gradient", &bh); hit(bh, 14);
        button_soft(rx - text_w(F_MED, 13, "Gradient") - 32 - text_w(F_MED, 13, "Choose image") - 40, y + 14, "Choose image", &bh); hit(bh, 13);
        y = ny;
        const char* tones[3] = { "Frost", "Tint", "Solid" };
        const char* docks[3] = { "Dock", "Bar", "Rail" };
        const char* chrome[2] = { "Left", "Right" };
        const char* shapes[3] = { "Squircle", "Rounded", "Circle" };
        struct { const char* l; const char* d; const char** o; int n; int on; int act; } segs[4] = {
            { "Surface", "How the glass looks.", tones, 3, P.tone, 20 }, { "Dock", "Where your apps sit.", docks, 3, P.dock, 30 },
            { "Window buttons", "Left or right side.", chrome, 2, P.chrome, 40 }, { "Icon shape", "Used across the system.", shapes, 3, P.icons, 50 } };
        for (int s = 0; s < 4; s++) {
            ny = set_row(x, y, cw, segs[s].l, segs[s].d);
            float total = 4;
            for (int i = 0; i < segs[s].n; i++) total += text_w(F_MED, 13, segs[s].o[i]) + 24 + (i ? 2 : 0);
            rect_t hs[3];
            seg(rx - total, y + 12, segs[s].o, segs[s].n, segs[s].on, hs);
            for (int i = 0; i < segs[s].n; i++) hit(hs[i], segs[s].act + i);
            y = ny;
        }
        ny = set_row(x, y, cw, "Time zone", "The clock shows the computer's time (UTC) moved by this.");
        snprintf(v, sizeof v, "UTC%c%d:%02d", P.tz >= 0 ? '+' : '-', abs(P.tz) / 60, abs(P.tz) % 60);
        rect_t m1, m2;
        button_soft(rx - 34 - 8 - 34 - text_w(F_REG, 13, v) - 12 - 20, y + 14, "\xE2\x88\x92", &m1);
        text_r(F_REG, 13, rx - 34 - 8 - 6, y + 21, T.text, v);
        button_soft(rx - 34 - 10, y + 14, "+", &m2);
        hit(m1, 60);
        hit(m2, 61);
        y = ny;
        break;
    }
    case 3: {
        float ny = set_row(x, y, cw, "Ethernet", "Shared via the host's Wi-Fi or Ethernet.");
        set_value(rx, y, si.net_up ? "Connected" : "Waiting for DHCP");
        y = ny;
        format_ip(v, sizeof v, si.ip);
        ny = set_row(x, y, cw, "IPv4 address", "Assigned by DHCP");
        set_value(rx, y, v);
        y = ny;
        format_ip(v, sizeof v, route_info.gateway);
        ny = set_row(x, y, cw, "Gateway", "Default route");
        set_value(rx, y, v);
        y = ny;
        format_ip(v, sizeof v, route_info.dns);
        ny = set_row(x, y, cw, "DNS", "Name server");
        set_value(rx, y, v);
        y = ny;
        snprintf(v, sizeof v, "%llu in, %llu out", (unsigned long long)si.rx, (unsigned long long)si.tx);
        ny = set_row(x, y, cw, "Packets", "Since this start.");
        set_value(rx, y, v);
        y = ny;
        rect_t go;
        set_row(x, y, cw, "Google Chrome", "Uses a separate session on this PC.");
        button_soft(rx - text_w(F_MED, 13, "Open Browser") - 32, y + 14, "Open Browser", &go);
        hit(go, 71);
        break;
    }
    case 4: {
        float ny = set_row(x, y, cw, "Show notifications", "They show in the island at the top for a few seconds. Focus in Control Center turns them off.");
        toggle(rx - 40, y + 14, !P.focus);
        hit(R((int)rx - 40, (int)y + 14, 40, 24), 70);
        y = ny;
        break;
    }
    case 5: {
        snprintf(v, sizeof v, "%u of %u online", si.online, si.cpus);
        float ny = set_row(x, y, cw, "Cores", "Hail Mary spreads programs over them.");
        set_value(rx, y, v);
        y = ny;
        fmt_size(si.mem_total, v, sizeof v);
        ny = set_row(x, y, cw, "Memory", "What the kernel can hand out.");
        set_value(rx, y, v);
        y = ny;
        snprintf(v, sizeof v, "Stage %u", si.stage);
        ny = set_row(x, y, cw, "Proxima kernel", "The stages are in docs/RABBIT_HOP.md.");
        set_value(rx, y, v);
        y = ny;
        uint64_t up = si.uptime_ms / 1000;
        snprintf(v, sizeof v, "%llu:%02llu:%02llu", (unsigned long long)(up / 3600), (unsigned long long)(up / 60 % 60), (unsigned long long)(up % 60));
        ny = set_row(x, y, cw, "Running for", "Since this start.");
        set_value(rx, y, v);
        break;
    }
    case 6: {
        float ny = set_row(x, y, cw, "App permissions", "Kept answers to apps' questions: consent in Terminal.");
        set_value(rx, y, "Ask first");
        y = ny;
        ny = set_row(x, y, cw, "Home folders", "Each account's files are encrypted with its password.");
        set_value(rx, y, "Encrypted");
        y = ny;
        ny = set_row(x, y, cw, "Secure attention", "F12 always gives the keyboard and the screen back to the kernel's console.");
        set_value(rx, y, "F12");
        break;
    }
    case 7: font_settings(R((int)x, (int)y, (int)cw, b.y + b.h - (int)y)); break;
    }
}

static void settings_draw(win_t* w, rect_t b) {
    if (w->sub == 2) { gallery_draw(w,b); return; }
    if (w->sub == 1) { wall_picker_draw(w, b); return; }
    nset_hits = 0;
    fill_rect(R(b.x, b.y, 200, b.h), T.titlebar);
    line_v(b.x + 200, b.y, b.h, with_alpha(T.hairline_soft, 0.6f));
    fill_rect(R(b.x + 201, b.y, b.w - 201, b.h), with_alpha(T.surface, 0.0f));
    float sx = b.x + 12, sy = b.y + 12;
    grad_rrect(sx + 8, sy + 8, 38, 38, 19, HEX(0x7c5cff), HEX(0x2997ff), 160);
    icon("user", sx + 8 + 9, sy + 8 + 9, 20, 2, HEX(0xFFFFFF));
    text(F_SEMI, 14, sx + 8 + 38 + 11, sy + 10, T.text, si.session[0] ? si.session : si.users ? "Not logged in" : "root");
    text(F_REG, 11.5f, sx + 8 + 38 + 11, sy + 29, T.muted, si.users ? "Console account" : "No accounts yet");
    float cy = sy + 8 + 38 + 14;
    for (int i = 0; i < NCATS; i++) {
        int on = w->sel == i;
        static const uint32_t tint[][2] = { { 0x5aa7ff, 0x2f6fe8 }, { 0x7f7bff, 0x4c46d8 }, { 0x4d5566, 0x262b36 }, { 0x43a7ff, 0x1a73e8 },
                                            { 0xff6b6b, 0xe5384d }, { 0x3fd07f, 0x17a05b }, { 0x6c8cff, 0x3a56c9 }, { 0x9aa0aa, 0x5a6068 } };
        if (on) fill_rrect(sx, cy, 176, 33, 8, T.accent);
        else if (in_rect(R((int)sx, (int)cy, 176, 33), mouse_x, mouse_y)) fill_rrect(sx, cy, 176, 33, 8, T.hairline_soft);
        grad_rrect(sx + 6, cy + 5.5f, 22, 22, 6, HEX(tint[i][0]), HEX(tint[i][1]), 180);
        if (CATS[i][0]) icon(CATS[i][0], sx + 6 + 4, cy + 5.5f + 4, 14, 2, HEX(0xFFFFFF));
        else text_c(F_BOLD, 10.5f, sx + 17, cy + 10.5f, HEX(0xFFFFFF), "Aa");
        text(F_REG, 13.5f, sx + 6 + 22 + 10, cy + 8, on ? HEX(0xFFFFFF) : T.text, CATS[i][1]);
        hit(R((int)sx, (int)cy, 176, 33), 100 + i);
        cy += 35;
    }
    text_ls(F_SEMI, 22, b.x + 201 + 26, b.y + 26, T.text, CATS[w->sel][1], -0.4f);
    // the page's rows sit on a card: draw them once to see how far they
    // go, then the card, then the rows again on it
    rect_t pg = R(b.x + 202, b.y + 26 + 47 - 2, b.w - 202, b.h - 26 - 45);
    uint32_t* kept = w->sel != 7 ? keep_rect(pg) : NULL;
    int hits0 = nset_hits;
    set_first_y = b.y + 26 + 47;
    settings_page(w, b);
    if (kept) {
        int yb = changed_bottom(kept, pg);
        fade_from(kept, pg, 0);
        if (yb > 0) {
            float cx = b.x + 201 + 26 - 16, cy0 = b.y + 26 + 47 - 6, cwd = b.w - 201 - 52 + 32;
            fill_rrect(cx, cy0, cwd, yb + 14 - cy0, 12, P.theme ? RGBA(255, 255, 255, 200) : RGBA(255, 255, 255, 14));
            hairline_rrect(cx, cy0, cwd, yb + 14 - cy0, 12, T.hairline_soft);
            nset_hits = hits0;
            settings_page(w, b);
        }
    }
}

static void lock_from_settings(void);
static int settings_click(win_t* w, int x, int y, int down) {
    if (!down) return 0;
    for (int i = 0; i < nset_hits; i++) {
        if (!in_rect(set_hits[i], x, y)) continue;
        int a = set_hit_act[i];
        if (a >= 200 && a < 200 + LOCK_NFACES) P.lockface = a - 200;
        else if (a >= 100 && a < 100 + NCATS) w->sel = a - 100;
        else if (a == 1) lock_from_settings();
        else if (a == 10 || a == 11) { P.theme = a - 10; theme_apply(); if (P.wall) wall_build(); }
        else if (a == 12) { P.tone = P.tone == 2 ? 0 : 2; theme_apply(); wall_build(); }
        else if (a == 13) {
            wall_picker_clear(w);
            struct stat st;
            if (!stat(gallery_path(0),&st)) {
                w->sub=2; w->scroll=P.gallery>0 && P.gallery<=GALLERY_N ? P.gallery-1 : GRID_N;
                camera_present=!stat(gallery_path(CAMERA),&st);
                w->camera=w->scroll>=CAMERA && camera_present;
                if (!w->camera && w->scroll>=CAMERA) w->scroll=GRID_N;
                w->look=P.wall_fit==1;
            } else { w->sub=1; w->scroll=0; strcpy(w->path,"/"); }
        }
        else if (a == 14) { P.wall = 1; wall_build(); }
        else if (a >= 20 && a < 23) { P.tone = a - 20; theme_apply(); wall_build(); }
        else if (a >= 30 && a < 33) P.dock = a - 30;
        else if (a >= 40 && a < 42) P.chrome = a - 40;
        else if (a >= 50 && a < 53) P.icons = a - 50;
        else if (a == 60) P.tz -= 30;
        else if (a == 61) P.tz += 30;
        else if (a == 70) P.focus = !P.focus;
        else if (a == 71) { open_app(A_BROWSER); return 1; }
        else if (a == 80 || a == 81) P.lockclk = a - 80;
        else if (a == 82) P.motion = !P.motion;
        else if (a == 84 || a == 85) { P.palette = a - 84; theme_apply(); }
        else if (a == 86) P.lockrow = !P.lockrow;
        else if (a >= 87 && a <= 89) P.island = a - 87;
        else if (a >= FONT_FACE && a <= FONT_RESET) {
            if (a < FONT_SIZE) P.ui_face = a - FONT_FACE;
            else if (a < FONT_CONTRAST) P.read_size = a - FONT_SIZE;
            else if (a == FONT_CONTRAST) P.high_contrast = !P.high_contrast;
            else P.ui_face = P.read_size = P.high_contrast = 0;
            theme_apply();
        }
        if (P.tz < -720) P.tz = -720;
        if (P.tz > 840) P.tz = 840;
        prefs_save();
        damage_all();
        return 1;
    }
    return 0;
}


static void empty_app(rect_t b, int app) {
    fill_rect(b, T.surface);
    float s = 64, cx = b.x + b.w / 2.f - s / 2, cy = b.y + b.h * 0.38f - 96;
    app_icon(app, cx, cy, s, -1);
    const char* t = "", *d = "";
    switch (app) {
    case A_LOGOS: t = "LOGOS isn't installed"; d = "The on-device assistant will run only inside Proxima, from a model the kernel keeps sealed. It comes in a later stage."; break;
    case A_STUDIO: t = "Studio isn't installed"; d = "Pictures from a local model need the model service first; it comes in a later stage."; break;
    case A_MODELS: t = "No models on this disk"; d = "The model service that keeps weights sealed to this machine comes in a later stage."; break;
    case A_LAUNCHER: t = "No projects yet"; d = "Projects come with the model service and LOGOS in a later stage."; break;
    }
    blank_state(b, t, d);
}

// --- The app table ------------------------------------------------------------------------------------
void app_draw(win_t* w, rect_t body, int focused) {
    (void)focused;
    switch (w->app) {
    case A_TERMINAL: terminal_draw(w, body); break;
    case A_FINDER: finder_draw(w, body); break;
    case A_MONITOR: monitor_draw(w, body); break;
    case A_SETTINGS: settings_draw(w, body); break;
    case A_BROWSER: browser_draw(body); break;
    case A_MUSIC: player_draw(body); break;
    case A_NOTES: notes_draw(body); break;
    case A_CALENDAR: planner_draw(body); break;
    case A_CALC: calc_draw(body); break;
    case A_PHOTOS: photos_draw(body); break;
    case A_CLOCK: clock_draw(body); break;
    case A_PROGRAM: prog_draw(w, body); break;
    default: empty_app(body, w->app); break;
    }
}

int app_click(win_t* w, rect_t body, int x, int y, int down) {
    switch (w->app) {
    case A_FINDER: return finder_click(w, body, x, y, down);
    case A_BROWSER: return down && browser_click(body, x, y);
    case A_MUSIC: return down && player_click(body,x,y);
    case A_NOTES: return down && notes_click(body,x,y);
    case A_CALENDAR: return down && planner_click(body,x,y);
    case A_CALC: return down && calc_click(body,x,y);
    case A_PHOTOS: return down && photos_click(body,x,y);
    case A_CLOCK: return down && clock_click(body,x,y);
    case A_SETTINGS:
        if (w->sub == 2) return down && gallery_click(w,body,x,y);
        if (w->sub == 1) return down && wall_picker_click(w,body,x,y);
        return settings_click(w,x,y,down);
    default: return 0;
    }
}

int app_key(win_t* w, char c) {
    if(w->app==A_FINDER) {
        unsigned k=(unsigned char)c;
        rect_t b=win_body(w);
        if(w->look) {
            if(c==27 || c==' ' || c=='\b') return finder_click(w,b,b.x,b.y,1);
            return 0;
        }
        if(c=='\b') return finder_back(w);
        if(c==27) {w->pick[0]=0;return 1;}
        finder_load(w);
        if(!nents)return 0;
        int lv=fview[w->id&63],cols=lv?1:finder_cols(R(0,0,b.w-189,b.h)),rows=lv?(b.h-58-20-FPATH-4)/FROW:(b.h-58-FPATH-4)/130;
        if(rows<1)rows=1;
        int i=0;
        while(i<nents && strcmp(ents[i].n,w->pick))i++;
        int picked=i<nents;
        if(k==PXK_HOME)i=0;
        else if(k==PXK_END)i=nents-1;
        else if(k==PXK_LEFT || k==PXK_RIGHT || k==PXK_UP || k==PXK_DOWN || k==PXK_PAGE_UP || k==PXK_PAGE_DOWN)
            i=picked?i+(k==PXK_LEFT?-1:k==PXK_RIGHT?1:k==PXK_UP?-cols:k==PXK_DOWN?cols:k==PXK_PAGE_UP?-rows*cols:rows*cols):0;
        else if((c=='\n' || c==' ') && picked) {
            fent_t* f=&ents[i];
            if(!f->dir) finder_open_file(w,f);
            else {
                size_t len=strlen(w->path);
                if(len+strlen(f->n)+2<=sizeof w->path) {
                    snprintf(w->path+len,sizeof w->path-len,"%s%s",len==1?"":"/",f->n);
                    w->pick[0]=0;w->scroll=0;
                }
            }
            return 1;
        } else return 0;
        if(i<0)i=0;
        if(i>=nents)i=nents-1;
        if(i/cols<w->scroll)w->scroll=i/cols;
        if(i/cols>=w->scroll+rows)w->scroll=i/cols-rows+1;
        snprintf(w->pick,sizeof w->pick,"%s",ents[i].n);
        return 1;
    }
    if (w->app == A_TERMINAL) return terminal_key(w, c);
    if (w->app == A_BROWSER) return browser_key(c);
    if (w->app == A_MUSIC) return player_key(c);
    if (w->app == A_NOTES) return notes_key(c);
    if (w->app == A_CALENDAR) return planner_key(c);
    if (w->app == A_CALC) return calc_key(c);
    if (w->app == A_PHOTOS) return photos_key(c);
    if (w->app == A_CLOCK) return clock_key(c);
    return 0;
}

void app_tick(win_t* w, rect_t body) {
    if (w->app == A_MONITOR || w->app == A_SETTINGS || w->app == A_CLOCK) damage(body);
    if (w->app == A_CALENDAR) {
        static int last_day=-1;
        int year,mo,d,wd,h,m;
        local_time(&year,&mo,&d,&wd,&h,&m);
        if(d!=last_day) { damage(body); last_day=d; }
    }
}

void app_ticks_all(void) { monitor_tick(); }

void app_close(win_t* w) {
    if (w->app == A_BROWSER) browser_close();
    if (w->app == A_MUSIC) player_close();
    if (w->app == A_NOTES) notes_close();
    if (w->app == A_CALENDAR) planner_close();
    if (w->app == A_PHOTOS) photos_close();
    if (w->lookimg) { plutovg_surface_destroy(w->lookimg); w->lookimg = NULL; }
    if (w->app == A_FINDER) ents_for = -1;
}

// the shell's lock, for the Account page
void shell_lock(void);
static void lock_from_settings(void) { shell_lock(); }
