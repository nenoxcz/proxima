#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "fb.h"
#include "gui.h"
#include "terminal.h"
#include "px_cold.h"
#include "desk.h"


static struct window* window_list = NULL;
static struct window* dragged_window = NULL;

static struct window win_file_manager;
static struct window win_sys_monitor;
static struct window win_terminal;

// Put a window on top of the stack, opening it if it was closed
static void wm_open_or_raise(struct window* win) {
    struct window* prev = NULL;
    for (struct window* c = window_list; c; prev = c, c = c->next) {
        if (c == win) {
            if (prev) {
                prev->next = c->next;
                c->next = window_list;
                window_list = c;
            }
            return;
        }
    }
    win->next = window_list;
    window_list = win;
}


void draw_window(struct window* win, int is_active) {
    if (!win) return;
    draw_fill_rect(win->x, win->y, win->width, win->height, win->bg_color);
    
    uint32_t title_bar_color = is_active ? 0x2A52BE : 0x555555;
    draw_fill_rect(win->x, win->y, win->width, 22, title_bar_color);
    draw_string(win->title, win->x + 8, win->y + 5, 0xFFFFFF, 1);
    
    draw_fill_rect(win->x + win->width - 20, win->y + 3, 16, 16, 0xCC3333);
    draw_char('X', win->x + win->width - 16, win->y + 7, 0xFFFFFF, 1);
    
    draw_rect(win->x, win->y, win->width, win->height, 0x333333);
    
    if (mystrcmp(win->title, "System Monitor") == 0) {
        draw_system_monitor_content(win);
    } else if (mystrcmp(win->title, "File Manager") == 0) {
        draw_file_manager_content(win);
    } else if (win == &win_terminal) {
        draw_terminal_content(win);
    }
}

void draw_dock() {
    if (!fb) return;
    int dock_w = 400;
    int dock_h = 45;
    int dock_x = (fb->width - dock_w) / 2;
    int dock_y = fb->height - dock_h - 10;
    
    draw_fill_rect(dock_x, dock_y, dock_w, dock_h, 0x1A1A1A);
    draw_rect(dock_x, dock_y, dock_w, dock_h, 0x555555);
    
    int icon_size = 28;
    int icon_y = dock_y + (dock_h - icon_size) / 2;
    
    draw_fill_rect(dock_x + 30, icon_y, icon_size, icon_size, 0x336699);
    draw_char('S', dock_x + 30 + 10, icon_y + 10, 0xFFFFFF, 1);
    
    draw_fill_rect(dock_x + 90, icon_y, icon_size, icon_size, 0x996633);
    draw_char('F', dock_x + 90 + 10, icon_y + 10, 0xFFFFFF, 1);
    
    draw_fill_rect(dock_x + 150, icon_y, icon_size, icon_size, 0x333333);
    draw_char('T', dock_x + 150 + 10, icon_y + 10, 0xFFFFFF, 1);
    
    draw_string("ProximaOS v2", dock_x + 230, dock_y + 18, 0x00FF00, 1);
}

void draw_window_recursive(struct window* win) {
    if (!win) return;
    draw_window_recursive(win->next);
    fb_clip(win->x, win->y, win->width, win->height);
    draw_window(win, (win == window_list));
    fb_clip_none();
}

// The desktop gradient never changes, so it is drawn once into bg_cache.
// fb_shadow holds what the screen shows now; a compose writes to the screen
// only the part of each row that changed (screen memory is slow to write).
static uint32_t* bg_cache;
uint32_t* fb_shadow;
static int shadow_valid;

static void fill_background(uint32_t* dst) {
    uint32_t w = fb_w, h = fb_h, wh = fb_w + fb_h;
    for (uint32_t y = 0; y < h; y++) {
        uint32_t g = 0x18 + (y * 0x10) / h;
        uint32_t* row = dst + (size_t)y * fb_stride;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t r = 0x11 + (x * 0x15) / w;
            uint32_t b = 0x33 + ((x + y) * 0x20) / wh;
            row[x] = ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (b & 0xFF);
        }
    }
}

struct rect { int x, y, w, h; };
#define MAX_RECTS 16
static struct rect prev_rects[MAX_RECTS];
static int prev_count = -1;   // -1: nothing drawn yet, redo the whole screen

// Clip r to the screen; 0 when nothing is left
static int clip_rect(struct rect* r) {
    int64_t x0 = r->x, y0 = r->y, x1 = (int64_t)r->x + r->w, y1 = (int64_t)r->y + r->h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int64_t)fb_w) x1 = fb_w;
    if (y1 > (int64_t)fb_h) y1 = fb_h;
    if (x0 >= x1 || y0 >= y1) return 0;
    r->x = x0; r->y = y0; r->w = x1 - x0; r->h = y1 - y0;
    return 1;
}

// Send rows [y0, y1) x [x0, x1) of the back buffer to the screen, only the
// part of each row that differs from what the screen shows
static void present_rect(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    uint32_t* screen = (uint32_t*)fb->address;
    for (uint32_t y = y0; y < y1; y++) {
        size_t off = (size_t)y * fb_stride;
        const uint32_t* a = backbuffer + off;
        const uint32_t* b = fb_shadow + off;
        uint32_t s = x0;
        if ((s & 1) && s < x1 && a[s] == b[s]) s++;
        if (!(s & 1))   // rows start 8-byte aligned (pitch is a multiple of 8)
            while (s + 2 <= x1 && *(const uint64_t*)(a + s) == *(const uint64_t*)(b + s)) s += 2;
        while (s < x1 && a[s] == b[s]) s++;
        if (s == x1) continue;
        uint32_t e = x1;
        while (e > s && a[e - 1] == b[e - 1]) e--;
        memcpy(screen + off + s, a + s, (size_t)(e - s) * 4);
        memcpy(fb_shadow + off + s, a + s, (size_t)(e - s) * 4);
    }
}

static int collect_rects(struct window* win, struct rect* out, int n) {
    if (!win || n >= MAX_RECTS - 2) return n;
    n = collect_rects(win->next, out, n);
    if (n >= MAX_RECTS - 2) return n;
    out[n++] = (struct rect){ win->x, win->y, win->width, win->height };
    return n;
}

// Stage 68: graphics_compose (.pxl_text5, at the end of this file) draws
// nothing while the desktop program has the screen; the drawing stays
// here, where it always was, under a new name
__attribute__((noinline)) static void graphics_compose_body(void) {
    if (!fb || !backbuffer) return;
    
    // What this frame draws: windows, the dock, the mouse cursor
    int dock_w = 400, dock_h = 45;
    int dock_x = ((int)fb_w - dock_w) / 2, dock_y = (int)fb_h - dock_h - 10;
    struct rect cur[MAX_RECTS];
    int n = collect_rects(window_list, cur, 0);
    cur[n++] = (struct rect){ dock_x, dock_y, dock_w, dock_h };
    cur[n++] = (struct rect){ mouse_x, mouse_y, 16, 16 };
    int k = 0;
    for (int i = 0; i < n; i++) if (clip_rect(&cur[i])) cur[k++] = cur[i];
    n = k;
    
    // Areas to repaint: where something is now or was last frame. The rest
    // of the back buffer and the screen already show the background.
    int partial = bg_cache && fb_shadow && shadow_valid && prev_count >= 0;
    struct rect dmg[2 * MAX_RECTS];
    int nd = 0;
    if (partial) {
        for (int i = 0; i < n; i++) dmg[nd++] = cur[i];
        for (int i = 0; i < prev_count; i++) {
            int dup = 0;
            for (int j = 0; j < n; j++)
                if (cur[j].x == prev_rects[i].x && cur[j].y == prev_rects[i].y &&
                    cur[j].w == prev_rects[i].w && cur[j].h == prev_rects[i].h) { dup = 1; break; }
            if (!dup) dmg[nd++] = prev_rects[i];
        }
        for (int i = 0; i < nd; i++)
            for (int y = dmg[i].y; y < dmg[i].y + dmg[i].h; y++) {
                size_t off = (size_t)y * fb_stride + dmg[i].x;
                memcpy(backbuffer + off, bg_cache + off, (size_t)dmg[i].w * 4);
            }
    } else if (bg_cache) {
        memcpy(backbuffer, bg_cache, (size_t)fb_stride * 4 * fb_h);
    } else {
        fill_background(backbuffer);
    }
    
    // Each part draws only inside its own rect, so nothing lands outside
    // the areas that get repainted
    fb_clip(dock_x, dock_y, dock_w, dock_h);
    draw_dock();
    draw_window_recursive(window_list);
    fb_clip(mouse_x, mouse_y, 16, 16);
    draw_cursor(mouse_x, mouse_y);
    fb_clip_none();
    
    if (partial) {
        for (int i = 0; i < nd; i++)
            present_rect(dmg[i].x, dmg[i].y, dmg[i].x + dmg[i].w, dmg[i].y + dmg[i].h);
    } else {
        uint32_t* screen = (uint32_t*)fb->address;
        for (uint32_t y = 0; y < fb_h; y++) {
            size_t off = (size_t)y * fb_stride;
            memcpy(screen + off, backbuffer + off, (size_t)fb_w * 4);
            if (fb_shadow) memcpy(fb_shadow + off, backbuffer + off, (size_t)fb_w * 4);
        }
        shadow_valid = fb_shadow != NULL;
    }
    for (int i = 0; i < n; i++) prev_rects[i] = cur[i];
    prev_count = n;
}

// Map fresh pages at virt for size bytes; NULL when out of memory
static uint32_t* map_buffer(uint64_t virt, size_t size) {
    size_t num_pages = (size + 4095) / 4096;
    for (size_t i = 0; i < num_pages; i++) {
        void* phys = pmm_alloc_page();
        if (!phys) return NULL;
        vmm_map_page(kernel_pml4, virt + i * 4096, (uint64_t)phys, PTE_PRESENT | PTE_WRITE);
    }
    return (uint32_t*)virt;
}

void init_backbuffer() {
    write_serial("[GUI] init_backbuffer start. kernel_pml4="); write_serial_hex((uint64_t)kernel_pml4); write_serial("\n");
    if (!fb) {
        write_serial("[GUI] fb is NULL!\n");
        return;
    }
    write_serial("[GUI] fb width="); write_serial_hex(fb->width); write_serial("\n");
    write_serial("[GUI] fb height="); write_serial_hex(fb->height); write_serial("\n");
    write_serial("[GUI] fb pitch="); write_serial_hex(fb->pitch); write_serial("\n");
    write_serial("[GUI] fb bpp="); write_serial_hex(fb->bpp); write_serial("\n");
    
    size_t size = fb->pitch * fb->height;
    size_t num_pages = (size + 4095) / 4096;
    write_serial("[GUI] size="); write_serial_hex(size); write_serial(" pages="); write_serial_hex(num_pages); write_serial("\n");
    
    uint64_t virt_start = 0xffff900010000000ULL;
    
    write_serial("[GUI] mapping pages...\n");
    for (size_t i = 0; i < num_pages; i++) {
        void* phys = pmm_alloc_page();
        if (i == 0 || i == num_pages - 1) {
            write_serial(" i="); write_serial_hex(i);
            write_serial(" phys="); write_serial_hex((uint64_t)phys);
            write_serial("\n");
        }
        vmm_map_page(kernel_pml4, virt_start + i * 4096, (uint64_t)phys, PTE_PRESENT | PTE_WRITE);
    }
    
    write_serial("[GUI] pages mapped. reloading CR3...\n");
    // Flush TLB (reload CR3) to activate new page tables
    __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" : : : "rax", "memory");
    write_serial("[GUI] CR3 reloaded. filling backbuffer...\n");
    
    backbuffer = (uint32_t*)virt_start;
    fb_cache_dims();
    
    // Background cache and screen shadow after the back buffer, 2 MB aligned,
    // below the LAPIC window at virt_start + 256 MB
    uint64_t slot = (size + 0x1FFFFF) & ~0x1FFFFFULL;
    if (3 * slot <= 0x10000000ULL) {
        bg_cache = map_buffer(virt_start + slot, size);
        if (bg_cache) fb_shadow = map_buffer(virt_start + 2 * slot, size);
        __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" : : : "rax", "memory");
        if (bg_cache) fill_background(bg_cache);
    }
    
    // Initialize demo windows
    win_file_manager.x = 80;
    win_file_manager.y = 80;
    win_file_manager.width = 300;
    win_file_manager.height = 200;
    win_file_manager.title = "File Manager";
    win_file_manager.bg_color = 0xF0F0F0;
    win_file_manager.is_dragging = 0;
    win_file_manager.next = &win_sys_monitor;
    
    win_sys_monitor.x = 200;
    win_sys_monitor.y = 150;
    win_sys_monitor.width = 400;
    win_sys_monitor.height = 250;
    win_sys_monitor.title = "System Monitor";
    win_sys_monitor.bg_color = 0xE6E6FA;
    win_sys_monitor.is_dragging = 0;
    win_sys_monitor.next = NULL;
    
    win_terminal.x = 640;
    win_terminal.y = 110;
    win_terminal.width = 432;
    win_terminal.height = 290;
    win_terminal.title = "Terminal";
    win_terminal.bg_color = 0x101418;
    win_terminal.is_dragging = 0;
    win_terminal.next = &win_file_manager;

    window_list = &win_terminal;
    
    write_serial("[GUI] composing initial screen...\n");
    graphics_compose();
    write_serial("[GUI] Double-buffering initialized.\n");
}

// --- PS/2 Mouse Driver ---

// --- Window manager mouse handling (drag, focus, close, dock) ---
// Called by the PS/2 mouse driver with one decoded packet.
void wm_handle_mouse(int rel_x, int rel_y, int left_button) {
    if (!fb) return;
    int new_x = mouse_x + rel_x;
    int new_y = mouse_y - rel_y;
    
    if (new_x < 0) new_x = 0;
    if (new_x >= (int)fb->width) new_x = fb->width - 1;
    if (new_y < 0) new_y = 0;
    if (new_y >= (int)fb->height) new_y = fb->height - 1;
    
    mouse_x = new_x;
    mouse_y = new_y;
    
    int left_clicked = left_button;
    static int prev_left_clicked = 0;
    int left_clicked_edge = left_clicked && !prev_left_clicked;
    prev_left_clicked = left_clicked;
    
    // Drag and Drop & Focus Management
    if (left_clicked) {
        if (!dragged_window) {
            struct window* prev = NULL;
            struct window* curr = window_list;
            int hit_window = 0;
            while (curr) {
                if (mouse_x >= curr->x && mouse_x < curr->x + curr->width &&
                    mouse_y >= curr->y && mouse_y < curr->y + 22) {
                    
                    hit_window = 1;
                    // Check if L-click is on [X] close button
                    if (mouse_x >= curr->x + curr->width - 20 && mouse_x < curr->x + curr->width - 4 &&
                        mouse_y >= curr->y + 3 && mouse_y < curr->y + 19) {
                        if (prev) {
                            prev->next = curr->next;
                        } else {
                            window_list = curr->next;
                        }
                        break;
                    }
                    
                    // Bring to front
                    if (prev) {
                        prev->next = curr->next;
                        curr->next = window_list;
                        window_list = curr;
                    }
                    
                    dragged_window = curr;
                    curr->is_dragging = 1;
                    curr->drag_offset_x = mouse_x - curr->x;
                    curr->drag_offset_y = mouse_y - curr->y;
                    break;
                }
                prev = curr;
                curr = curr->next;
            }
            
            if (!hit_window && left_clicked_edge && fb) {
                int dock_w = 400;
                int dock_h = 45;
                int dock_x = (fb->width - dock_w) / 2;
                int dock_y = fb->height - dock_h - 10;
                int icon_y_start = dock_y + 8;
                int icon_y_end = dock_y + 36;
                
                if (mouse_y >= icon_y_start && mouse_y <= icon_y_end) {
                    if (mouse_x >= dock_x + 30 && mouse_x <= dock_x + 58) {
                        wm_open_or_raise(&win_sys_monitor);      // S
                    } else if (mouse_x >= dock_x + 90 && mouse_x <= dock_x + 118) {
                        wm_open_or_raise(&win_file_manager);     // F
                    } else if (mouse_x >= dock_x + 150 && mouse_x <= dock_x + 178) {
                        wm_open_or_raise(&win_terminal);         // T
                    }
                }
            }
        } else {
            dragged_window->x = mouse_x - dragged_window->drag_offset_x;
            dragged_window->y = mouse_y - dragged_window->drag_offset_y;
            
            if (dragged_window->x < -dragged_window->width + 50) dragged_window->x = -dragged_window->width + 50;
            if (dragged_window->x > (int)fb->width - 50) dragged_window->x = (int)fb->width - 50;
            if (dragged_window->y < 0) dragged_window->y = 0;
            if (dragged_window->y > (int)fb->height - 30) dragged_window->y = (int)fb->height - 30;
        }
    } else {
        if (dragged_window) {
            dragged_window->is_dragging = 0;
            dragged_window = NULL;
        }
    }
    
    graphics_compose();
}

// Stage 68: the console draws only while no desktop program has the screen
PX_SIDE5 void graphics_compose(void) {
    if (!fb || !backbuffer) return;
    if (desk_compose_check()) { prev_count = -1; return; }   // the next one redraws everything
    graphics_compose_body();
}
