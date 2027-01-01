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
// Snapshot on the console CPU, without copying or exposing pending passwords.
const char *terminal_screen_row(int row);
int terminal_screen_last(void);
const char *terminal_directory(void);
int terminal_at_home(void);
void console_input(char c);

#endif
