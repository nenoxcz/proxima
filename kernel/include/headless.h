#pragma once
// No screen: shell and printk on the serial port (drivers/headless.c)
extern int px_headless;
void headless_start(void);   // kmain: no screen found
void headless_echo(char c);
void headless_input_init(void);
void terminal_headless_flush(void);   // gui/terminal.c: send the row being typed
