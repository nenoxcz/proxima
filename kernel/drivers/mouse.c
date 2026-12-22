#include <stdint.h>
#include "io.h"
#include "serial.h"
#include "mouse.h"
#include "handle.h"
#include "gui.h"

void mouse_wait(uint8_t type) {
    uint32_t timeout = 100000;
    if (type == 0) {
        while (timeout--) {
            if ((inb(0x64) & 1) == 1) return;
        }
    } else {
        while (timeout--) {
            if ((inb(0x64) & 2) == 0) return;
        }
    }
}

void mouse_write(uint8_t write_val) {
    mouse_wait(1);
    outb(0x64, 0xD4);
    mouse_wait(1);
    outb(0x60, write_val);
}

uint8_t mouse_read() {
    mouse_wait(0);
    return inb(0x60);
}

void mouse_init() {
    uint8_t status;
    mouse_wait(1);
    outb(0x64, 0xA8);
    
    mouse_wait(1);
    outb(0x64, 0x20);
    mouse_wait(0);
    status = inb(0x60) | 2;
    
    mouse_wait(1);
    outb(0x64, 0x60);
    mouse_wait(1);
    outb(0x60, status);
    
    mouse_write(0xF6);
    mouse_read();
    
    mouse_write(0xF4);
    mouse_read();
    
    write_serial("[Mouse] PS/2 Mouse initialized.\n");
}

static uint8_t mouse_cycle = 0;
static uint8_t mouse_packet[3];


void mouse_handler_byte(uint8_t data) {
    switch (mouse_cycle) {
        case 0:
            if ((data & 8) == 8) {
                mouse_packet[0] = data;
                mouse_cycle = 1;
            }
            break;
        case 1:
            mouse_packet[1] = data;
            mouse_cycle = 2;
            break;
        case 2: {
            mouse_packet[2] = data;
            mouse_cycle = 0;

            int x_sign = (mouse_packet[0] & 0x10) != 0;
            int y_sign = (mouse_packet[0] & 0x20) != 0;

            int rel_x = mouse_packet[1];
            int rel_y = mouse_packet[2];

            if (x_sign) rel_x -= 256;
            if (y_sign) rel_y -= 256;

            handle_ptr_route(rel_x, rel_y, mouse_packet[0] & 7);   // the window manager, or a program (stage 49)
            break;
        }
    }
}
