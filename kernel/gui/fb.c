#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "fb.h"

volatile struct limine_framebuffer *fb = NULL;
uint32_t* backbuffer = NULL;

void draw_pixel(uint32_t x, uint32_t y, uint32_t color) {
    if (!fb || x >= fb->width || y >= fb->height) return;
    uint32_t *dest = backbuffer ? backbuffer : (uint32_t *)fb->address;
    size_t index = y * (fb->pitch / 4) + x;
    dest[index] = color;
}

void draw_char(char c, uint32_t start_x, uint32_t start_y, uint32_t color, uint32_t scale) {
    if (c < 32 || c > 127) c = 127;
    uint8_t idx = c - 32;
    for (int row = 0; row < 8; row++) {
        uint8_t row_data = font8x8[idx][row];
        for (int col = 0; col < 8; col++) {
            if (row_data & (1 << (7 - col))) {
                for (uint32_t sy = 0; sy < scale; sy++) {
                    for (uint32_t sx = 0; sx < scale; sx++) {
                        draw_pixel(start_x + col * scale + sx, start_y + row * scale + sy, color);
                    }
                }
            }
        }
    }
}

void clear_screen(uint32_t color) {
    if (!fb) return;
    uint32_t *fb_ptr = (uint32_t *)fb->address;
    size_t total_pixels = (fb->pitch / 4) * fb->height;
    for (size_t i = 0; i < total_pixels; i++) {
        fb_ptr[i] = color;
    }
}

void draw_gradient_bar(uint32_t start_x, uint32_t start_y, uint32_t width, uint32_t height) {
    for (uint32_t x = 0; x < width; x++) {
        uint8_t r = 0x00 + ((0x4f - 0x00) * x) / width;
        uint8_t g = 0xf2 - ((0xf2 - 0xac) * x) / width;
        uint8_t b = 0xfe;
        uint32_t color = (r << 16) | (g << 8) | b;
        for (uint32_t y = 0; y < height; y++) {
            draw_pixel(start_x + x, start_y + y, color);
        }
    }
}


void draw_string(const char* str, uint32_t x, uint32_t y, uint32_t color, uint32_t scale) {
    uint32_t cur_x = x;
    while (*str) {
        draw_char(*str, cur_x, y, color, scale);
        cur_x += 8 * scale;
        str++;
    }
}

void draw_fill_rect(int start_x, int start_y, int w, int h, uint32_t color) {
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            draw_pixel(start_x + x, start_y + y, color);
        }
    }
}

void draw_rect(int start_x, int start_y, int w, int h, uint32_t color) {
    for (int x = 0; x < w; x++) {
        draw_pixel(start_x + x, start_y, color);
        draw_pixel(start_x + x, start_y + h - 1, color);
    }
    for (int y = 0; y < h; y++) {
        draw_pixel(start_x, start_y + y, color);
        draw_pixel(start_x + w - 1, start_y + y, color);
    }
}

int mystrcmp(const char* s1, const char* s2) {
    while (*s1 && (*s1 == *s2)) {
        s1++;
        s2++;
    }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

