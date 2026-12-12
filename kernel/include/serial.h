#ifndef PROXIMA_SERIAL_H
#define PROXIMA_SERIAL_H
#include <stdint.h>

// COM1 serial debug output
void init_serial(void);
int is_transmit_empty(void);
void write_serial_char(char a);
void write_serial(const char* str);
void write_serial_hex(uint64_t val);

#endif
