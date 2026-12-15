#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "kstring.h"
#include "fb.h"
#include "gui.h"

// --- Classic 16x16 Cursor Arrow Shape (0=transparent, 1=white, 2=black border) ---
static const uint8_t cursor_arrow[16][16] = {
    {2,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {2,1,2,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {2,1,1,2,0,0,0,0,0,0,0,0,0,0,0,0},
    {2,1,1,1,2,0,0,0,0,0,0,0,0,0,0,0},
    {2,1,1,1,1,2,0,0,0,0,0,0,0,0,0,0},
    {2,1,1,1,1,1,2,0,0,0,0,0,0,0,0,0},
    {2,1,1,1,1,1,1,2,0,0,0,0,0,0,0,0},
    {2,1,1,1,1,1,1,1,2,0,0,0,0,0,0,0},
    {2,1,1,1,1,1,1,1,1,2,0,0,0,0,0,0},
    {2,1,1,1,1,1,2,2,2,2,2,0,0,0,0,0},
    {2,1,1,2,1,1,2,0,0,0,0,0,0,0,0,0},
    {2,1,2,0,2,1,1,2,0,0,0,0,0,0,0,0},
    {2,2,0,0,2,1,1,2,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,2,1,1,2,0,0,0,0,0,0,0},
    {0,0,0,0,0,2,1,1,2,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,2,2,2,0,0,0,0,0,0,0}
};

int mouse_x = 100;
int mouse_y = 100;
static int prev_mouse_x = 100;
static int prev_mouse_y = 100;
static uint32_t cursor_backup[16*16];
static int cursor_backed_up = 0;

void backup_cursor(int x, int y) {
    if (!fb || !backbuffer) return;
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 16; col++) {
            int px = x + col;
            int py = y + row;
            if (px < (int)fb->width && py < (int)fb->height) {
                cursor_backup[row * 16 + col] = backbuffer[py * (fb->pitch / 4) + px];
            } else {
                cursor_backup[row * 16 + col] = 0;
            }
        }
    }
    cursor_backed_up = 1;
}

void restore_cursor(int x, int y) {
    if (!fb || !backbuffer || !cursor_backed_up) return;
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 16; col++) {
            int px = x + col;
            int py = y + row;
            if (px < (int)fb->width && py < (int)fb->height) {
                backbuffer[py * (fb->pitch / 4) + px] = cursor_backup[row * 16 + col];
            }
        }
    }
    cursor_backed_up = 0;
}

void draw_cursor(int x, int y) {
    if (!fb || !backbuffer) return;
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 16; col++) {
            int px = x + col;
            int py = y + row;
            if (px < (int)fb->width && py < (int)fb->height) {
                uint8_t color_type = cursor_arrow[row][col];
                if (color_type == 1) {
                    backbuffer[py * (fb->pitch / 4) + px] = 0xFFFFFF;
                } else if (color_type == 2) {
                    backbuffer[py * (fb->pitch / 4) + px] = 0x000000;
                }
            }
        }
    }
}

void blit_rect(int x, int y, int w, int h) {
    if (!fb || !backbuffer) return;
    uint32_t* phys_lfb = (uint32_t*)fb->address;
    uint32_t pitch_pixels = fb->pitch / 4;
    for (int row = 0; row < h; row++) {
        int py = y + row;
        if (py >= (int)fb->height) break;
        int px = x;
        int copy_pixels = w;
        if (px + copy_pixels > (int)fb->width) {
            copy_pixels = (int)fb->width - px;
        }
        if (copy_pixels > 0) {
            memcpy(&phys_lfb[py * pitch_pixels + px], &backbuffer[py * pitch_pixels + px], copy_pixels * 4);
            if (fb_shadow) memcpy(&fb_shadow[py * pitch_pixels + px], &backbuffer[py * pitch_pixels + px], copy_pixels * 4);
        }
    }
}


void graphics_update_cursor(int new_x, int new_y) {
    if (!fb || !backbuffer) return;
    restore_cursor(prev_mouse_x, prev_mouse_y);
    blit_rect(prev_mouse_x, prev_mouse_y, 16, 16);
    
    backup_cursor(new_x, new_y);
    draw_cursor(new_x, new_y);
    blit_rect(new_x, new_y, 16, 16);
    
    prev_mouse_x = new_x;
    prev_mouse_y = new_y;
}
