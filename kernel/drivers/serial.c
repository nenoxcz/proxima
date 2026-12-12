#include <stdint.h>
#include <stddef.h>
#include "io.h"
#include "serial.h"
#include "spinlock.h"

// One CPU writes a whole line at a time
static spinlock_t serial_lock = SPINLOCK_INIT;

// --- Serial Debugging (COM1) ---
#define COM1 0x3F8

void init_serial() {
    outb(COM1 + 1, 0x00);    // Disable all interrupts
    outb(COM1 + 3, 0x80);    // Enable DLAB (set baud rate divisor)
    outb(COM1 + 0, 0x03);    // Set divisor to 3 (lo byte) 38400 baud
    outb(COM1 + 1, 0x00);    //                  (hi byte)
    outb(COM1 + 3, 0x03);    // 8 bits, no parity, one stop bit
    outb(COM1 + 2, 0xC7);    // Enable FIFO, clear them, 14-byte threshold
    outb(COM1 + 4, 0x0B);    // IRQs enabled, RTS/DSR set
}

int is_transmit_empty() {
    return inb(COM1 + 5) & 0x20;
}

void write_serial_char(char a) {
    while (is_transmit_empty() == 0);
    outb(COM1, a);
}

void write_serial(const char* str) {
    uint64_t flags = spin_lock_irqsave(&serial_lock);
    for (size_t i = 0; str[i] != '\0'; i++) {
        if (str[i] == '\n') {
            write_serial_char('\r');
        }
        write_serial_char(str[i]);
    }
    spin_unlock_irqrestore(&serial_lock, flags);
}

void write_serial_hex(uint64_t val) {
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 0; i < 16; i++) {
        int nibble = (val >> ((15 - i) * 4)) & 0xF;
        buf[i+2] = (nibble < 10) ? ('0' + nibble) : ('a' + nibble - 10);
    }
    buf[18] = '\0';
    write_serial(buf);
}

