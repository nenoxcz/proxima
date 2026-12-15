#ifndef PROXIMA_FB_H
#define PROXIMA_FB_H
#include <stdint.h>
#include "limine.h"

// Framebuffer state and drawing primitives (gui/fb.c, gui/font.c)
extern volatile struct limine_framebuffer* fb;
extern uint32_t* backbuffer;
extern const uint8_t font8x8[96][8];
extern uint32_t fb_w, fb_h, fb_stride;   // set by fb_cache_dims()
void fb_cache_dims(void);
void fb_clip(int x, int y, int w, int h);  // limit back-buffer drawing to a rect
void fb_clip_none(void);
extern uint32_t* fb_shadow;              // what the screen shows (gui/wm.c)

void draw_pixel(uint32_t x, uint32_t y, uint32_t color);
void draw_char(char c, uint32_t start_x, uint32_t start_y, uint32_t color, uint32_t scale);
void clear_screen(uint32_t color);
void draw_gradient_bar(uint32_t start_x, uint32_t start_y, uint32_t width, uint32_t height);
void draw_string(const char* str, uint32_t x, uint32_t y, uint32_t color, uint32_t scale);
void draw_fill_rect(int start_x, int start_y, int w, int h, uint32_t color);
void draw_rect(int start_x, int start_y, int w, int h, uint32_t color);
int mystrcmp(const char* s1, const char* s2);

#endif
