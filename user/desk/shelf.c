// shelf.c - the island's shelf and the desktop's copying (stage 78, Shelf Hop).
//
// The shelf keeps files the user drops on the island: it holds where they are
// (not a second copy), so a kept file is the same file, with the same owner and
// rights. Nothing is handed to any program by being kept; the user hands a file
// on by dragging it somewhere or by the island's buttons, and then only that
// one file goes, to the app it was handed to.
//
// Copying runs a little at a time between frames, so the screen stays live and
// the island can show how far it is. Folders are copied with what is in them.
// A name that is taken gets " copy" (then " copy 2" ...), as Finder does.
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "desk.h"
#include "shelf.h"

// --- the shelf -----------------------------------------------------------------------
static shelf_item_t items[SHELF_MAX];
static int nitems;
static char shelf_dir[96];
static int shelf_loaded;
int shelf_ver;

static const char* base_name(const char* p) {
    const char* s = strrchr(p, '/');
    return s && s[1] ? s + 1 : p;
}

static void item_stat(shelf_item_t* it) {
    struct stat st;
    if (stat(it->path, &st) == 0) { it->gone = 0; it->dir = S_ISDIR(st.st_mode); it->size = it->dir ? 0 : (uint64_t)st.st_size; }
    else it->gone = 1;
}

static void shelf_file(char* out, int cap) { snprintf(out, (size_t)cap, "%sSHELF.DAT", shelf_dir); }

static void shelf_save(void) {
    if (!shelf_loaded) return;
    char p[128];
    shelf_file(p, sizeof p);
    FILE* f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "PXSHELF1\n");
    for (int i = 0; i < nitems; i++) fprintf(f, "%s\n", items[i].path);
    fclose(f);
}

// the shelf is the signed-in user's: it lives in their home (which is sealed)
void shelf_sync(void) {
    char dir[96];
#ifdef DESK_HOST
    strcpy(dir, "./");
#else
    if (si.users && !si.session[0]) { if (shelf_loaded) { nitems = 0; shelf_loaded = 0; shelf_dir[0] = 0; shelf_ver++; } return; }
    if (si.users) snprintf(dir, sizeof dir, "/HOME/%s/", si.session);
    else {
        struct stat st;
        strcpy(dir, !stat("/APPS/PROXIMA.DESKTOP", &st) && S_ISDIR(st.st_mode) ? "/APPS/PROXIMA.DESKTOP/" : "/");
    }
#endif
    if (shelf_loaded && !strcmp(dir, shelf_dir)) return;
    snprintf(shelf_dir, sizeof shelf_dir, "%s", dir);
    nitems = 0;
    shelf_loaded = 1;
    shelf_ver++;
    char p[128];
    shelf_file(p, sizeof p);
    FILE* f = fopen(p, "rb");
    if (!f) return;
    char line[300];
    if (!fgets(line, sizeof line, f) || strncmp(line, "PXSHELF1", 8)) { fclose(f); return; }
    while (nitems < SHELF_MAX && fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!n || line[0] != '/' || n >= sizeof items[0].path) continue;
        shelf_item_t* it = &items[nitems++];
        memset(it, 0, sizeof *it);
        snprintf(it->path, sizeof it->path, "%s", line);
        snprintf(it->name, sizeof it->name, "%s", base_name(line));
        item_stat(it);
    }
    fclose(f);
}

int shelf_count(void) { return nitems; }
const shelf_item_t* shelf_item(int i) { return i >= 0 && i < nitems ? &items[i] : NULL; }

// 1: kept now, 0: it was kept already, -1: the shelf is full or the file is not there
int shelf_add(const char* path) {
    shelf_sync();
    for (int i = 0; i < nitems; i++) if (!strcmp(items[i].path, path)) return 0;
    if (nitems >= SHELF_MAX || strlen(path) >= sizeof items[0].path) return -1;
    shelf_item_t it;
    memset(&it, 0, sizeof it);
    snprintf(it.path, sizeof it.path, "%s", path);
    snprintf(it.name, sizeof it.name, "%s", base_name(path));
    item_stat(&it);
    if (it.gone) return -1;
    // the newest first
    memmove(items + 1, items, sizeof items[0] * (size_t)nitems);
    items[0] = it;
    nitems++;
    shelf_ver++;
    shelf_save();
    return 1;
}

void shelf_remove(int i) {
    if (i < 0 || i >= nitems) return;
    memmove(items + i, items + i + 1, sizeof items[0] * (size_t)(nitems - i - 1));
    nitems--;
    shelf_ver++;
    shelf_save();
}

void shelf_clear(void) { nitems = 0; shelf_ver++; shelf_save(); }

// files can be moved or removed behind the shelf's back: look again now and then
void shelf_refresh(void) {
    for (int i = 0; i < nitems; i++) {
        int g = items[i].gone;
        item_stat(&items[i]);
        if (g != items[i].gone) shelf_ver++;
    }
}

const char* file_kind(const char* name, int dir) {
    if (dir) return "folder";
    const char* e = strrchr(name, '.');
    if (!e) return "doc";
    if (!strcasecmp(e, ".mp3") || !strcasecmp(e, ".wav")) return "music";
    if (!strcasecmp(e, ".png") || !strcasecmp(e, ".jpg") || !strcasecmp(e, ".jpeg") || !strcasecmp(e, ".webp")) return "image";
    if (!strcasecmp(e, ".exe") || !strcasecmp(e, ".elf")) return "terminal";
    return "doc";
}

// --- copying ---------------------------------------------------------------------------
#define COPY_OPS 4096
typedef struct { char src[256], dst[256]; int dir; uint64_t size; } op_t;
static op_t* ops;
static int nops, op_at;
static FILE *cin, *cout;
static char* cbuf;
static copy_info_t ci;

const copy_info_t* copy_info(void) { return &ci; }
int copy_busy(void) { return ci.active; }

static int exists(const char* p) { struct stat st; return stat(p, &st) == 0; }

// "name.ext" in dir, or "name copy.ext", "name copy 2.ext" ... when it is taken
static void free_name(const char* dir, const char* name, char* out, size_t cap) {
    snprintf(out, cap, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", name);
    if (!exists(out)) return;
    const char* dot = strrchr(name, '.');
    int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
    for (int k = 1; k < 1000; k++) {
        char tail[16];
        if (k == 1) snprintf(tail, sizeof tail, " copy"); else snprintf(tail, sizeof tail, " copy %d", k);
        snprintf(out, cap, "%s%s%.*s%s%s", dir, strcmp(dir, "/") ? "/" : "", stem, name, tail, dot && dot != name ? dot : "");
        if (!exists(out)) return;
    }
}

static int add_op(const char* src, const char* dst, int dir, uint64_t size) {
    if (nops >= COPY_OPS || strlen(src) >= 256 || strlen(dst) >= 256) return 0;
    op_t* o = &ops[nops++];
    snprintf(o->src, sizeof o->src, "%s", src);
    snprintf(o->dst, sizeof o->dst, "%s", dst);
    o->dir = dir; o->size = size;
    if (!dir) { ci.total += size; ci.files++; }
    return 1;
}

static int walk(const char* src, const char* dst, int depth) {
    struct stat st;
    if (stat(src, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) return add_op(src, dst, 0, (uint64_t)st.st_size);
    if (depth > 16 || !add_op(src, dst, 1, 0)) return 0;
    DIR* d = opendir(src);
    if (!d) return 0;
    struct dirent* e;
    int ok = 1;
    while (ok && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char s2[300], d2[300];
        snprintf(s2, sizeof s2, "%s/%s", src, e->d_name);
        snprintf(d2, sizeof d2, "%s/%s", dst, e->d_name);
        ok = walk(s2, d2, depth + 1);
    }
    closedir(d);
    return ok;
}

// dir is inside (or is) p
static int inside(const char* dir, const char* p) {
    size_t n = strlen(p);
    return !strncmp(dir, p, n) && (dir[n] == 0 || dir[n] == '/');
}

static void copy_fail(const char* what, const char* why) {
    if (cin) { fclose(cin); cin = NULL; }
    if (cout) { fclose(cout); cout = NULL; if (op_at < nops) remove(ops[op_at].dst); }
    ci.active = 0;
    ci.failed = 1;
    ci.ended = now_ms();
    snprintf(ci.error, sizeof ci.error, "%s: %s", what, why);
    notify(A_FINDER, "Couldn't copy", ci.error);
}

// 1: started. src are whole paths; they go into the folder dst.
int copy_start(const char* const* src, int n, const char* dst) {
    if (ci.active || n <= 0) return 0;
    if (!ops) ops = malloc(sizeof *ops * COPY_OPS);
    if (!cbuf) cbuf = malloc(COPY_CHUNK);
    if (!ops || !cbuf) return 0;
    struct stat st;
    if (stat(dst, &st) != 0 || !S_ISDIR(st.st_mode)) { notify(A_FINDER, "Couldn't copy", "The place to copy to is not a folder."); return 0; }
    memset(&ci, 0, sizeof ci);
    nops = op_at = 0;
    int tops = 0;
    for (int i = 0; i < n; i++) {
        if (inside(dst, src[i])) { notify(A_FINDER, "Couldn't copy", "A folder can't be copied into itself."); nops = 0; return 0; }
        // dropping a file back into its own folder makes a copy next to it, like Finder
        char to[300];
        free_name(dst, base_name(src[i]), to, sizeof to);
        if (!walk(src[i], to, 0)) { notify(A_FINDER, "Couldn't copy", nops >= COPY_OPS ? "There are too many files in it (4096 at most)." : "A file could not be read."); nops = 0; return 0; }
        tops++;
    }
    ci.active = 1;
    ci.items = tops;
    ci.started = now_ms();
    snprintf(ci.name, sizeof ci.name, "%s", base_name(src[0]));
    snprintf(ci.dest, sizeof ci.dest, "%s", base_name(dst));
    if (!strcmp(dst, "/")) snprintf(ci.dest, sizeof ci.dest, "Disk");
    return 1;
}

// a piece of the work, for about budget_ms; 1 while there is more
int copy_step(unsigned budget_ms) {
    if (!ci.active) return 0;
    uint64_t t0 = now_ms();
    int pieces = 0;
    while (op_at < nops && now_ms() - t0 < budget_ms && pieces++ < 32) {
        op_t* o = &ops[op_at];
        if (o->dir) {
            if (mkdir(o->dst, 0755) != 0 && errno != EEXIST) { copy_fail(base_name(o->dst), strerror(errno)); return 0; }
            op_at++;
            continue;
        }
        if (!cin) {
            cin = fopen(o->src, "rb");
            if (!cin) { copy_fail(base_name(o->src), strerror(errno)); return 0; }
            cout = fopen(o->dst, "wb");
            if (!cout) { int e = errno; fclose(cin); cin = NULL; copy_fail(base_name(o->dst), strerror(e)); return 0; }
            snprintf(ci.now, sizeof ci.now, "%s", base_name(o->src));
        }
        size_t got = fread(cbuf, 1, COPY_CHUNK, cin);
        if (got && fwrite(cbuf, 1, got, cout) != got) { copy_fail(base_name(o->dst), errno ? strerror(errno) : "the disk did not take it"); return 0; }
        ci.done += got;
        if (got < COPY_CHUNK) {
            if (ferror(cin)) { copy_fail(base_name(o->src), "it could not be read"); return 0; }
            fclose(cin); cin = NULL;
            if (fclose(cout) != 0) { cout = NULL; copy_fail(base_name(o->dst), "the disk did not take it"); return 0; }
            cout = NULL;
            ci.files_done++;
            op_at++;
        }
    }
    uint64_t t = now_ms();
    if (t > ci.started) ci.rate = (uint64_t)((double)ci.done * 1000.0 / (double)(t - ci.started));
    if (op_at >= nops) {
        ci.active = 0;
        ci.ended = t;
        char body[200];
        char sz[24];
        fmt_size(ci.done, sz, sizeof sz);
        if (ci.items == 1) snprintf(body, sizeof body, "%s (%s) is in %s now", ci.name, sz, ci.dest);
        else snprintf(body, sizeof body, "%d items (%s) are in %s now", ci.items, sz, ci.dest);
        notify(A_FINDER, "Copied", body);
        finder_refresh();
        return 0;
    }
    return 1;
}

// --- dragging files ----------------------------------------------------------------------
fdrag_t fdrag;

void file_drag_arm(int src, int shelf_i, const char* path, int dir, int x, int y) {
    memset(&fdrag, 0, sizeof fdrag);
    fdrag.armed = 1;
    fdrag.src = src;
    fdrag.shelf_i = shelf_i;
    fdrag.dir = dir;
    fdrag.sx = x; fdrag.sy = y;
    snprintf(fdrag.path, sizeof fdrag.path, "%s", path);
    snprintf(fdrag.name, sizeof fdrag.name, "%s", base_name(path));
}
