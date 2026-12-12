#ifndef PROXIMA_KEYBOARD_H
#define PROXIMA_KEYBOARD_H
#include <stdint.h>

// PS/2 keyboard, scancode set 1 (drivers/keyboard.c)
void keyboard_init(void);
void keyboard_handler_byte(uint8_t scancode);

#endif
