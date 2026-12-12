#ifndef PROXIMA_TERMINAL_H
#define PROXIMA_TERMINAL_H

struct window;

// GUI terminal window with a small built-in shell (gui/terminal.c)
void terminal_init(void);
void terminal_putc(char c);
void terminal_puts(const char* s);
void terminal_on_char(char c);
void draw_terminal_content(struct window* win);

#endif
