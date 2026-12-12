#ifndef PROXIMA_CONSOLE_H
#define PROXIMA_CONSOLE_H
#include <stdint.h>

// Boot-time scrolling text console drawn on the framebuffer
void term_clear(void);
void term_scroll(void);
void term_putc(char c);
void term_puts(const char* s);
void print_num(uint64_t num, int base, int sign);
void printk(const char* fmt, ...);

#endif
