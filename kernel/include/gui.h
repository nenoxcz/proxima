#ifndef PROXIMA_GUI_H
#define PROXIMA_GUI_H
#include <stdint.h>

struct window {
    int x, y;
    int width, height;
    const char* title;
    uint32_t bg_color;
    int is_dragging;
    int drag_offset_x, drag_offset_y;
    struct window* next;
};

// gui/cursor.c
extern int mouse_x;
extern int mouse_y;
void backup_cursor(int x, int y);
void restore_cursor(int x, int y);
void draw_cursor(int x, int y);
void blit_rect(int x, int y, int w, int h);

// gui/apps.c
void draw_system_monitor_content(struct window* win);
void draw_file_manager_content(struct window* win);

// gui/wm.c
void draw_window(struct window* win, int is_active);
void draw_dock(void);
void draw_window_recursive(struct window* win);
void graphics_compose(void);
void graphics_update_cursor(int new_x, int new_y);
void init_backbuffer(void);
void wm_handle_mouse(int rel_x, int rel_y, int left_button);

#endif
