#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "fb.h"
#include "gui.h"


static struct window* window_list = NULL;
static struct window* dragged_window = NULL;

static struct window win_file_manager;
static struct window win_sys_monitor;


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
    draw_window(win, (win == window_list));
}

void graphics_compose() {
    if (!fb || !backbuffer) return;
    
    uint32_t pitch_div_4 = fb->pitch / 4;
    for (uint32_t y = 0; y < fb->height; y++) {
        for (uint32_t x = 0; x < fb->width; x++) {
            uint8_t r = 0x11 + (x * 0x15) / fb->width;
            uint8_t g = 0x18 + (y * 0x10) / fb->height;
            uint8_t b = 0x33 + ((x + y) * 0x20) / (fb->width + fb->height);
            backbuffer[y * pitch_div_4 + x] = (r << 16) | (g << 8) | b;
        }
    }
    
    draw_dock();
    draw_window_recursive(window_list);
    draw_cursor(mouse_x, mouse_y);
    
    memcpy((uint32_t*)fb->address, backbuffer, fb->pitch * fb->height);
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
    
    window_list = &win_file_manager;
    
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
                    // System Monitor Icon (S)
                    if (mouse_x >= dock_x + 30 && mouse_x <= dock_x + 58) {
                        int in_list = 0;
                        struct window* c = window_list;
                        while (c) {
                            if (c == &win_sys_monitor) { in_list = 1; break; }
                            c = c->next;
                        }
                        if (!in_list) {
                            win_sys_monitor.next = window_list;
                            window_list = &win_sys_monitor;
                        } else {
                            struct window* p_prev = NULL;
                            struct window* p_curr = window_list;
                            while (p_curr) {
                                if (p_curr == &win_sys_monitor) {
                                    if (p_prev) {
                                        p_prev->next = p_curr->next;
                                        p_curr->next = window_list;
                                        window_list = p_curr;
                                    }
                                    break;
                                }
                                p_prev = p_curr;
                                p_curr = p_curr->next;
                            }
                        }
                    }
                    // File Manager Icon (F)
                    else if (mouse_x >= dock_x + 90 && mouse_x <= dock_x + 118) {
                        int in_list = 0;
                        struct window* c = window_list;
                        while (c) {
                            if (c == &win_file_manager) { in_list = 1; break; }
                            c = c->next;
                        }
                        if (!in_list) {
                            win_file_manager.next = window_list;
                            window_list = &win_file_manager;
                        } else {
                            struct window* p_prev = NULL;
                            struct window* p_curr = window_list;
                            while (p_curr) {
                                if (p_curr == &win_file_manager) {
                                    if (p_prev) {
                                        p_prev->next = p_curr->next;
                                        p_curr->next = window_list;
                                        window_list = p_curr;
                                    }
                                    break;
                                }
                                p_prev = p_curr;
                                p_curr = p_curr->next;
                            }
                        }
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
