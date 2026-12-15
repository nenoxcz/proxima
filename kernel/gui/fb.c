#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "fb.h"

volatile struct limine_framebuffer *fb = NULL;
uint32_t* backbuffer = NULL;

// Screen size kept in plain variables once the back buffer exists, so
// drawing doesn't reload the (volatile) framebuffer record for every pixel.
uint32_t fb_w, fb_h, fb_stride;
// Drawing to the back buffer stays inside [clip_x0, clip_x1) x [clip_y0, clip_y1)
static uint32_t clip_x0, clip_y0, clip_x1, clip_y1;

void fb_cache_dims(void) {
    if (!fb) return;
    fb_w = fb->width; fb_h = fb->height; fb_stride = fb->pitch / 4;
    fb_clip_none();
}

void fb_clip_none(void) { clip_x0 = 0; clip_y0 = 0; clip_x1 = fb_w; clip_y1 = fb_h; }

void fb_clip(int x, int y, int w, int h) {
    int64_t x0 = x, y0 = y, x1 = (int64_t)x + w, y1 = (int64_t)y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int64_t)fb_w) x1 = fb_w;
    if (y1 > (int64_t)fb_h) y1 = fb_h;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    clip_x0 = x0; clip_y0 = y0; clip_x1 = x1; clip_y1 = y1;
}

void draw_pixel(uint32_t x, uint32_t y, uint32_t color) {
    if (backbuffer && fb_w) {
        if (x >= clip_x0 && x < clip_x1 && y >= clip_y0 && y < clip_y1)
            backbuffer[(size_t)y * fb_stride + x] = color;
        return;
    }
    if (!fb || x >= fb->width || y >= fb->height) return;
    uint32_t *dest = backbuffer ? backbuffer : (uint32_t *)fb->address;
    size_t index = y * (fb->pitch / 4) + x;
    dest[index] = color;
}

void draw_char(char c, uint32_t start_x, uint32_t start_y, uint32_t color, uint32_t scale) {
    if (c < 32 || c > 127) c = 127;
    uint8_t idx = c - 32;
    // Common case: scale 1, whole glyph on screen, drawing to the back buffer
    if (scale == 1 && backbuffer && fb_w && start_x >= clip_x0 && start_y >= clip_y0 &&
        start_x < clip_x1 && start_y < clip_y1 && start_x + 8 <= clip_x1 && start_y + 8 <= clip_y1) {
        uint32_t* row_p = backbuffer + (size_t)start_y * fb_stride + start_x;
        for (int row = 0; row < 8; row++, row_p += fb_stride) {
            uint8_t row_data = font8x8[idx][row];
            if (!row_data) continue;
            for (int col = 0; col < 8; col++)
                if (row_data & (1 << (7 - col))) row_p[col] = color;
        }
        return;
    }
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
    if (backbuffer && fb_w) {
        // Clip once, then fill whole rows (same pixels as the slow loop)
        int64_t x0 = start_x, y0 = start_y, x1 = x0 + (w > 0 ? w : 0), y1 = y0 + (h > 0 ? h : 0);
        if (x0 < (int64_t)clip_x0) x0 = clip_x0;
        if (y0 < (int64_t)clip_y0) y0 = clip_y0;
        if (x1 > (int64_t)clip_x1) x1 = clip_x1;
        if (y1 > (int64_t)clip_y1) y1 = clip_y1;
        if (x0 >= x1 || y0 >= y1) return;
        uint64_t c2 = ((uint64_t)color << 32) | color;
        for (int64_t y = y0; y < y1; y++) {
            uint32_t* p = backbuffer + (size_t)y * fb_stride + x0;
            size_t n = (size_t)(x1 - x0);
            if (((uint64_t)p & 7) && n) { *p++ = color; n--; }
            uint64_t q = n / 2;
            uint64_t d = (uint64_t)p;
            __asm__ volatile("rep stosq" : "+D"(d), "+c"(q) : "a"(c2) : "memory");
            if (n & 1) p[n - 1] = color;
        }
        return;
    }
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

