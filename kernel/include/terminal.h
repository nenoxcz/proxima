#ifndef PROXIMA_TERMINAL_H
#define PROXIMA_TERMINAL_H

struct window;

// GUI terminal window with a small built-in shell (gui/terminal.c)
void terminal_init(void);
void terminal_putc(char c);
void terminal_puts(const char* s);
void terminal_on_char(char c);

// From any core: queue text for the terminal (drawn by core 0)
void terminal_post(const char* s);
// Core 0: move queued text into the terminal
void terminal_drain(void);
void draw_terminal_content(struct window* win);

#endif
