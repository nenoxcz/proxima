#ifndef PROXIMA_MOUSE_H
#define PROXIMA_MOUSE_H
#include <stdint.h>

// PS/2 mouse (drivers/mouse.c)
void mouse_wait(uint8_t type);
void mouse_write(uint8_t write_val);
uint8_t mouse_read(void);
void mouse_init(void);
void mouse_handler_byte(uint8_t data);

#endif
