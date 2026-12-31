// apps.c - the app windows' bodies (apps.jsx). Terminal is the kernel's
// console; File Explorer shows the disk; System Monitor, Settings and the
// Control Center read the kernel's numbers. The AI apps of the design
// (LOGOS, Studio, Model Manager, Project Launcher) and the Browser are not
// in Proxima yet: their windows say so instead of showing sample data.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "desk.h"
#include "lock.h"

float text_tnum(int f, float size, float x, float y, col_t c, const char* s, float ls);
float text_tnum_w(int f, float size, const char* s, float ls);
extern float cpu_hist_pub[40];
static float mem_hist[40], disk_hist[40];

static void card(float x, float y, float w, float h) {
    fill_rrect(x, y, w, h, 14, T.surface);
    hairline_rrect(x, y, w, h, 14, T.hairline);
}

static void fmt_size(uint64_t b, char* out, int cap) {
    if (b < 1024) snprintf(out, (size_t)cap, "%u B", (unsigned)b);
    else if (b < 1024 * 1024) snprintf(out, (size_t)cap, "%u KB", (unsigned)((b + 1023) / 1024));
    else if (b < 1024ull * 1024 * 1024) snprintf(out, (size_t)cap, "%.1f MB", b / 1048576.0);
    else snprintf(out, (size_t)cap, "%.1f GB", b / 1073741824.0);
}

// --- Terminal: the console -------------------------------------------------------------
static void term_line(float x, float y, const char* s, int cur) {
    col_t green = HEX(0x34d27b), fg = HEX(0xd6d6dc), out = HEX(0x9a9aa6);
    const char* pr = "proxima> ";
    size_t pn = strlen(pr);
    if (!strncmp(s, pr, pn)) {
        float w = text(F_MONO, 13, x, y, green, "proxima>");
        float tx = x + w + text_w(F_MONO, 13, " ");
        float e = text(F_MONO, 13, tx, y, cur ? HEX(0xFFFFFF) : fg, s + pn);
        if (cur) fill_rect(R((int)(tx + e + 1), (int)y + 2, 7, 16), with_alpha(HEX(0xFFFFFF), 0.75f));
    } else {
        float e = text(F_MONO, 13, x, y, cur ? fg : out, s);
        if (cur) fill_rect(R((int)(x + e + 1), (int)y + 2, 7, 16), with_alpha(HEX(0xFFFFFF), 0.75f));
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

static const char* kind_of(const fent_t* f) {
    if (f->dir) return "folder";
    const char* e = strrchr(f->n, '.');
    if (e && (!strcasecmp(e, ".png") || !strcasecmp(e, ".jpg") || !strcasecmp(e, ".jpeg"))) return "image";
    return "doc";
}

typedef struct { const char* h; const char* ic; const char* label; const char* path; } place_t;
static const place_t PLACES[] = {
    { "Favorites", NULL, NULL, NULL }, { NULL, "disk", "Disk", "/" }, { NULL, "folder-sm", "Apps", "/APPS" },
    { NULL, "user", "Homes", "/HOME" }, { "Locations", NULL, NULL, NULL }, { NULL, "cpu", "System", "/SYSTEM" },
    { NULL, "folder-sm", "Boot (EFI)", "/EFI" },
};
#define NPLACES ((int)(sizeof PLACES / sizeof PLACES[0]))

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
    float x = m.x + 18, ty = m.y + 18;
    const char* last = strrchr(w->path, '/');
    const char* title = !strcmp(w->path, "/") ? "Disk" : last ? last + 1 : w->path;
    int deep = strcmp(w->path, "/") != 0;
    if (deep) { icon("chevron-l", x - 8 + 7, ty + 5, 16, 2, T.muted); x += 26; }
    text_ls(F_SEMI, 20, x, ty, T.text, title, -0.3f);
    char cnt[32];
    snprintf(cnt, sizeof cnt, "%d items", nents);
    text_r(F_REG, 12.5f, m.x + m.w - 18, ty + 6, T.muted, cnt);
    float gy = ty + 24 + 16;
    if (!nents) text_c(F_REG, 13.5f, m.x + m.w / 2.f, gy + 70, T.muted, "This folder is empty");
    int cols = finder_cols(m);
    float cw = (m.w - 36 - 6 * (cols - 1)) / (float)cols, chh = 124;
    int rows_fit = (int)((m.y + m.h - gy) / (chh + 6));
    if (w->scroll > nents / cols) w->scroll = 0;
    for (int i = w->scroll * cols; i < nents; i++) {
        int c = i % cols, r = i / cols - w->scroll;
        if (r >= rows_fit + 1) break;
        float ix = m.x + 18 + c * (cw + 6), iy = gy + r * (chh + 6);
        fent_t* f = &ents[i];
        int on = !strcmp(w->pick, f->n);
        if (on) fill_rrect(ix, iy, cw, chh, 12, T.accent_soft);
        else if (in_rect(R((int)ix, (int)iy, (int)cw, (int)chh), mouse_x, mouse_y)) fill_rrect(ix, iy, cw, chh, 12, T.hairline_soft);
        const char* k = kind_of(f);
        if (f->dir) icon("folder-sm", ix + cw / 2 - 22, iy + 14, 44, 1.4f, T.accent);
        else icon(k, ix + cw / 2 - 19, iy + 14 + 3, 38, 1.4f, T.muted);
        char lines[2][128];
        int nl = text_wrap(F_REG, 12.5f, f->n, cw - 12, lines, 2);
        for (int l = 0; l < nl; l++) {
            char cut[128];
            text_fit(F_REG, 12.5f, lines[l], cw - 12, cut, sizeof cut);
            text_c(F_REG, 12.5f, ix + cw / 2, iy + 14 + 44 + 7 + l * 15, T.text, cut);
        }
        char sz[24];
        if (f->dir) snprintf(sz, sizeof sz, "\xE2\x80\x94"); else fmt_size(f->size, sz, sizeof sz);
        text_c(F_REG, 11, ix + cw / 2, iy + 14 + 44 + 7 + nl * 15 + 4, T.muted, sz);
    }
    // more than fits: a scroll bar to click
    int total_rows = (nents + cols - 1) / cols;
    if (total_rows > rows_fit) {
        float th = m.y + m.h - gy - 8, k = (float)rows_fit / total_rows;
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
    w->look = 1;
    if (w->lookimg) { plutovg_surface_destroy(w->lookimg); w->lookimg = NULL; }
    w->lookbuf[0] = 0;
    char sz[24];
    fmt_size(f->size, sz, sizeof sz);
    if (!strcmp(kind_of(f), "image") && f->size < 8 * 1024 * 1024) {
        FILE* fp = fopen(p, "rb");
        if (fp) {
            unsigned char* d = malloc((size_t)f->size);
            if (d && fread(d, 1, (size_t)f->size, fp) == f->size) w->lookimg = plutovg_surface_load_from_image_data(d, (int)f->size);
            free(d);
            fclose(fp);
        }
        if (w->lookimg) return;
    }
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

static int finder_click(win_t* w, rect_t b, int x, int y, int down) {
    if (!down) return 0;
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
            if (y >= yy && y < yy + 30) { snprintf(w->path, sizeof w->path, "%s", PLACES[i].path); w->pick[0] = 0; w->scroll = 0; return 1; }
            yy += 32;
        }
        return 1;
    }
    float ty = m.y + 18;
    if (strcmp(w->path, "/") && in_rect(R(m.x + 6, (int)ty, 28, 26), x, y)) {
        char* s = strrchr(w->path, '/');
        if (s == w->path) w->path[1] = 0; else if (s) *s = 0;
        w->pick[0] = 0; w->scroll = 0;
        return 1;
    }
    finder_load(w);
    int cols = finder_cols(m);
    float gy = ty + 24 + 16, cw = (m.w - 36 - 6 * (cols - 1)) / (float)cols, chh = 124;
    int rows_fit = (int)((m.y + m.h - gy) / (chh + 6)), total_rows = (nents + cols - 1) / cols;
    if (total_rows > rows_fit && x >= m.x + m.w - 14) {
        if (y > m.y + m.h / 2) { if (w->scroll + rows_fit < total_rows) w->scroll++; } else if (w->scroll) w->scroll--;
        return 1;
    }
    for (int i = w->scroll * cols; i < nents; i++) {
        int c = i % cols, r = i / cols - w->scroll;
        float ix = m.x + 18 + c * (cw + 6), iy = gy + r * (chh + 6);
        if (!in_rect(R((int)ix, (int)iy, (int)cw, (int)chh), x, y)) continue;
        fent_t* f = &ents[i];
        if (!strcmp(w->pick, f->n)) {
            if (f->dir) {
                size_t l = strlen(w->path);
                snprintf(w->path + l, sizeof w->path - l, "%s%s", strcmp(w->path, "/") ? "/" : "", f->n);
                w->pick[0] = 0; w->scroll = 0;
            } else finder_open_file(w, f);
        } else snprintf(w->pick, sizeof w->pick, "%s", f->n);
        return 1;
    }
    w->pick[0] = 0;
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
        // the kernel counts the free space when something asks (df)
        snprintf(v, sizeof v, "%s", t2);
        snprintf(s, sizeof s, "free space: type df in Terminal");
    } else { snprintf(v, sizeof v, "\xE2\x80\x94"); snprintf(s, sizeof s, "no disk"); }
    stat_card(b.x + pad + 2 * (cw + 12), y, cw, "Disk", v, s, disk_hist, HEX(0xff7a59));
    float ty = y + 16 + 24 + 6 + 64 + 18 + 16 + 16, tw = b.w - 2 * pad;
    nprocs = sys_procs(procs, 32);
    float rows = nprocs < 14 ? nprocs : 14;
    float th = 37 + rows * 37;
    card(b.x + pad, ty, tw, th);
    float cx[4] = { b.x + pad + 16, b.x + pad + 16 + (tw - 32) * 2 / 5.f, b.x + pad + 16 + (tw - 32) * 3.5f / 5.f, b.x + pad + tw - 16 };
    text(F_SEMI, 12, cx[0], ty + 11, T.muted, "Process");
    text(F_SEMI, 12, cx[1], ty + 11, T.muted, "PID");
    text(F_SEMI, 12, cx[2], ty + 11, T.muted, "Core");
    text_r(F_SEMI, 12, cx[3], ty + 11, T.muted, "CPU");
    char fr[48];
    snprintf(fr, sizeof fr, "Desktop frame %u ms", frame_us / 1000);
    text_r(F_REG, 11.5f, b.x + pad + tw, ty - 20, T.faint, fr);
    line_h((int)(b.x + pad), (int)ty + 36, (int)tw, with_alpha(T.hairline_soft, 0.6f));
    for (int i = 0; i < nprocs && i < 14; i++) {
        float ry = ty + 37 + i * 37;
        if (i) line_h((int)(b.x + pad), (int)ry, (int)tw, with_alpha(T.hairline_soft, 0.6f));
        char n[20], pid[12], core[12], cpu[12];
        snprintf(n, sizeof n, "%s", procs[i].name);
        snprintf(pid, sizeof pid, "%d", procs[i].pid);
        if (procs[i].cpu >= 0 && procs[i].state == 1) snprintf(core, sizeof core, "%d", procs[i].cpu); else snprintf(core, sizeof core, procs[i].state == 2 ? "sleeping" : "ready");
        snprintf(cpu, sizeof cpu, "%u%%", procs[i].usage);
        text(F_MED, 13, cx[0], ry + 10, T.text, n);
        text_tnum(F_REG, 13, cx[1], ry + 10, T.muted, pid, 0);
        text(F_REG, 13, cx[2], ry + 10, T.muted, core);
        float cwid = text_tnum_w(F_REG, 13, cpu, 0);
        text_tnum(F_REG, 13, cx[3] - cwid, ry + 10, T.text, cpu, 0);
    }
}

static void monitor_tick(void) {
    memmove(mem_hist, mem_hist + 1, sizeof mem_hist[0] * 39);
    mem_hist[39] = si.mem_total ? 100.f * (si.mem_total - si.mem_free) / si.mem_total : 0;
    memmove(disk_hist, disk_hist + 1, sizeof disk_hist[0] * 39);
    disk_hist[39] = si.disk_total && si.disk_free ? 100.f * (si.disk_total - si.disk_free) / si.disk_total : 0;
}

// --- Settings ----------------------------------------------------------------------------------
static const char* CATS[7][2] = { { "user", "Account" }, { "clock", "Lock Screen" }, { "sun", "Appearance" }, { "wifi", "Network" }, { "bell", "Notifications" }, { "cpu", "Compute" }, { "lock", "Privacy" } };
#define NCATS 7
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

static float set_row(float x, float y, float w, const char* label, const char* desc) {
    line_h((int)x, (int)y, (int)w, with_alpha(T.hairline_soft, 0.6f));
    text(F_MED, 14.5f, x, y + 14, T.text, label);
    text(F_REG, 12.5f, x, y + 14 + 20, T.muted, desc);
    return y + 14 + 20 + 17 + 14;
}
static void set_value(float rx, float y, const char* v) { text_r(F_REG, 13, rx, y + 22, T.muted, v); }

static void settings_draw(win_t* w, rect_t b) {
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
        if (on) fill_rrect(sx, cy, 176, 33, 8, T.accent);
        icon(CATS[i][0], sx + 9, cy + 8.5f, 16, 2, on ? HEX(0xFFFFFF) : T.text);
        text(F_REG, 13.5f, sx + 9 + 26, cy + 8, on ? HEX(0xFFFFFF) : T.text, CATS[i][1]);
        hit(R((int)sx, (int)cy, 176, 33), 100 + i);
        cy += 35;
    }
    float x = b.x + 201 + 26, y = b.y + 26, cw = b.w - 201 - 52, rx = x + cw;
    text_ls(F_SEMI, 22, x, y, T.text, CATS[w->sel][1], -0.4f);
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
        ny = set_row(x, y, cw, "Wallpaper", "Your photo, or the design's gradient.");
        rect_t bh;
        const char* lab = P.wall ? "Use photo" : "Use gradient";
        button_soft(rx - text_w(F_MED, 13, lab) - 32, y + 14, lab, &bh);
        hit(bh, 13);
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
        if (si.net_up) snprintf(v, sizeof v, "%u.%u.%u.%u", si.ip >> 24, (si.ip >> 16) & 255, (si.ip >> 8) & 255, si.ip & 255);
        else snprintf(v, sizeof v, "None");
        float ny = set_row(x, y, cw, "Address", "Given by the network's DHCP server.");
        set_value(rx, y, v);
        y = ny;
        snprintf(v, sizeof v, "%llu in, %llu out", (unsigned long long)si.rx, (unsigned long long)si.tx);
        ny = set_row(x, y, cw, "Packets", "Since this start.");
        set_value(rx, y, v);
        y = ny;
        ny = set_row(x, y, cw, "Apps and the network", "An app asks before its first connection.");
        set_value(rx, y, "Ask first");
        break;
    }
    case 4: {
        float ny = set_row(x, y, cw, "Show notifications", "Banners at the top right. Focus in Control Center turns them off.");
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
        else if (a == 13) { P.wall = !P.wall; wall_build(); }
        else if (a >= 20 && a < 23) { P.tone = a - 20; theme_apply(); wall_build(); }
        else if (a >= 30 && a < 33) P.dock = a - 30;
        else if (a >= 40 && a < 42) P.chrome = a - 40;
        else if (a >= 50 && a < 53) P.icons = a - 50;
        else if (a == 60) P.tz -= 30;
        else if (a == 61) P.tz += 30;
        else if (a == 70) P.focus = !P.focus;
        else if (a == 80 || a == 81) P.lockclk = a - 80;
        else if (a == 82) P.motion = !P.motion;
        else if (a == 84 || a == 85) { P.palette = a - 84; theme_apply(); }
        else if (a == 86) P.lockrow = !P.lockrow;
        else if (a >= 87 && a <= 89) P.island = a - 87;
        if (P.tz < -720) P.tz = -720;
        if (P.tz > 840) P.tz = 840;
        prefs_save();
        damage_all();
        return 1;
    }
    return 0;
}

// --- What Proxima does not have yet ---------------------------------------------------------------
static void browser_draw(rect_t b) {
    fill_rect(R(b.x, b.y, b.w, 46), T.titlebar);
    line_h(b.x, b.y + 45, b.w, with_alpha(T.hairline_soft, 0.6f));
    icon("chevron-l", b.x + 12 + 7, b.y + 15, 16, 2, with_alpha(T.muted, 0.35f));
    icon("chevron-r", b.x + 12 + 38 + 7, b.y + 15, 16, 2, with_alpha(T.muted, 0.35f));
    icon("reload", b.x + 12 + 76 + 7, b.y + 15.5f, 15, 2, with_alpha(T.muted, 0.35f));
    float ax = b.x + 12 + 114 + 8, aw = b.w - (114 + 8) - 12 - 38 - 8 - 12;
    fill_rrect(ax, b.y + 8, aw, 30, 15, T.surface2);
    icon("lock", ax + 14, b.y + 16.5f, 13, 2, T.faint);
    text(F_REG, 13, ax + 14 + 21, b.y + 15, T.muted, "No web engine yet");
    icon("plus", b.x + b.w - 12 - 30 + 7, b.y + 15, 16, 2, with_alpha(T.muted, 0.35f));
    rect_t r = R(b.x, b.y + 46, b.w, b.h - 46);
    fill_rect(r, T.surface);
    blank_state(r, "The Browser isn't in Proxima yet", "Proxima has TCP and its own network stack; a web engine comes in a later stage.");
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
    default: empty_app(body, w->app); break;
    }
}

int app_click(win_t* w, rect_t body, int x, int y, int down) {
    switch (w->app) {
    case A_FINDER: return finder_click(w, body, x, y, down);
    case A_SETTINGS: return settings_click(w, x, y, down);
    default: return 0;
    }
}

int app_key(win_t* w, char c) {
    if (w->app == A_TERMINAL) return terminal_key(w, c);
    return 0;
}

void app_tick(win_t* w, rect_t body) {
    if (w->app == A_MONITOR || w->app == A_SETTINGS) damage(body);
}

void app_ticks_all(void) { monitor_tick(); }

void app_close(win_t* w) {
    if (w->lookimg) { plutovg_surface_destroy(w->lookimg); w->lookimg = NULL; }
    if (w->app == A_FINDER) ents_for = -1;
}

// the shell's lock, for the Account page
void shell_lock(void);
static void lock_from_settings(void) { shell_lock(); }
