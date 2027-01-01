// shelf.h - the island's shelf, copying and dragging files (stage 78, shelf.c)
#ifndef SHELF_H
#define SHELF_H
#include <stdint.h>

#define SHELF_MAX 24
typedef struct { char path[256]; char name[96]; uint64_t size; int dir, gone; } shelf_item_t;
extern int shelf_ver;                  // changes when the shelf does
void shelf_sync(void);                 // the signed-in user's shelf
int shelf_count(void);
const shelf_item_t* shelf_item(int i);
int shelf_add(const char* path);       // 1 kept, 0 already kept, -1 full or not there
void shelf_remove(int i);
void shelf_clear(void);
void shelf_refresh(void);
const char* file_kind(const char* name, int dir);   // an icon's name

#define COPY_CHUNK (256 * 1024)
typedef struct {
    int active, failed, items, files, files_done;
    uint64_t total, done, rate, started, ended;
    char name[96], now[96], dest[96], error[160];
} copy_info_t;
int copy_start(const char* const* src, int n, const char* dst_dir);
int copy_step(unsigned budget_ms);
int copy_busy(void);
const copy_info_t* copy_info(void);

// a file being dragged: from File Explorer (src 0) or the shelf (src 1)
typedef struct {
    int armed, on;             // pressed on a file; moved far enough to be a drag
    int moved;                 // the last press became a drag (so it was no click)
    int src, shelf_i, dir;
    int sx, sy;
    char path[256], name[96];
} fdrag_t;
extern fdrag_t fdrag;
void file_drag_arm(int src, int shelf_i, const char* path, int dir, int x, int y);
#endif
