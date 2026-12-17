#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "limine.h"
#include "fb.h"
#include "console.h"
#include "headless.h"

// --- Scrolling Terminal Console & printk ---
static uint32_t term_x = 0;
static uint32_t term_y = 6;
static const uint32_t scale = 2; // 16x16 characters
static const uint32_t char_width = 8 * 2;
static const uint32_t char_height = 8 * 2;
static const uint32_t text_color = 0xFFFFFF;
static const uint32_t bg_color = 0x0B0F19;

void term_clear() {
    clear_screen(bg_color);
    draw_gradient_bar(0, 0, fb ? fb->width : 0, 6);
    term_x = 0;
    term_y = 12;
}

void term_scroll() {
    if (!fb) return;
    uint32_t* fb_ptr = (uint32_t*)fb->address;
    size_t pitch_words = fb->pitch / 4;
    
    // Copy rows up
    for (size_t y = 12 + char_height; y < fb->height; y++) {
        for (size_t x = 0; x < fb->width; x++) {
            fb_ptr[(y - char_height) * pitch_words + x] = fb_ptr[y * pitch_words + x];
        }
    }
    
    // Clear bottom row
    for (size_t y = fb->height - char_height; y < fb->height; y++) {
        for (size_t x = 0; x < fb->width; x++) {
            fb_ptr[y * pitch_words + x] = bg_color;
        }
    }
    term_y -= char_height;
}

void term_putc(char c) {
    if (!fb) {
        headless_echo(c);   // no screen (headless): boot messages on serial
        return;
    }
    if (c == '\n') {
        term_x = 0;
        term_y += char_height;
        if (term_y >= fb->height - char_height) {
            term_scroll();
        }
        return;
    }
    if (c == '\r') {
        term_x = 0;
        return;
    }
    
    draw_char(c, term_x, term_y, text_color, scale);
    term_x += char_width + 1;
    
    if (term_x >= fb->width - char_width) {
        term_x = 0;
        term_y += char_height;
        if (term_y >= fb->height - char_height) {
            term_scroll();
        }
    }
}

void term_puts(const char* s) {
    for (size_t i = 0; s[i] != '\0'; i++) {
        term_putc(s[i]);
    }
}

void print_num(uint64_t num, int base, int sign) {
    char buf[32];
    int i = 0;
    
    if (sign && (int64_t)num < 0) {
        term_putc('-');
        num = -(int64_t)num;
    }
    
    do {
        uint64_t rem = num % base;
        buf[i++] = (rem < 10) ? ('0' + rem) : ('a' + rem - 10);
        num /= base;
    } while (num > 0);
    
    while (i > 0) {
        term_putc(buf[--i]);
    }
}

void printk(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    
    for (size_t i = 0; fmt[i] != '\0'; i++) {
        if (fmt[i] == '%') {
            i++;
            if (fmt[i] == '\0') break;
            
            switch (fmt[i]) {
                case 's': {
                    const char* s = va_arg(args, const char*);
                    term_puts(s ? s : "(null)");
                    break;
                }
                case 'd': {
                    int d = va_arg(args, int);
                    print_num(d, 10, 1);
                    break;
                }
                case 'u': {
                    unsigned int u = va_arg(args, unsigned int);
                    print_num(u, 10, 0);
                    break;
                }
                case 'x': {
                    unsigned int x = va_arg(args, unsigned int);
                    print_num(x, 16, 0);
                    break;
                }
                case 'p': {
                    uintptr_t p = va_arg(args, uintptr_t);
                    term_puts("0x");
                    print_num(p, 16, 0);
                    break;
                }
                case '%': {
                    term_putc('%');
                    break;
                }
                default:
                    term_putc('%');
                    term_putc(fmt[i]);
                    break;
            }
        } else {
            term_putc(fmt[i]);
        }
    }
    va_end(args);
}

