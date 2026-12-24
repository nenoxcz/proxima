// Headless boot: the loader found no screen (no framebuffer), as on a
// server, a compute node or QEMU -vga none. The kernel carries on without
// one: the shell takes its keys from the serial port (COM1, its receive
// interrupt on PIC line 4) and everything the shell and printk would draw
// also goes out on the serial port, so the machine is driven over a serial
// line. With a screen none of this runs; the only cost there is a
// px_headless test in the terminal's newline and in printk.
#include <stdint.h>
#include "io.h"
#include "serial.h"
#include "spinlock.h"
#include "idt.h"
#include "terminal.h"
#include "headless.h"
#include "px_cold.h"
#include "users.h"
#include "handle.h"
#include "consent.h"

#define COM1 0x3F8

PX_BSS int px_headless;
extern spinlock_t serial_lock;

// kmain found no screen. The message is a plain string, as long as the
// error line it replaced, so .rodata keeps its stage 37 layout.
PX_COLD void headless_start(void) {
    px_headless = 1;
    write_serial("[PROXIMA OS] No framebuffer, so running headless\r\n");
}

PX_COLD int headless_is_on(void) { return px_headless; }

PX_COLD void headless_echo(char c) {
    uint64_t fl = spin_lock_irqsave(&serial_lock);
    if (c == '\n') write_serial_char('\r');
    if (c == '\b') { write_serial_char('\b'); write_serial_char(' '); }
    write_serial_char(c);
    spin_unlock_irqrestore(&serial_lock, fl);
}

// Bytes from the serial line, as typed keys (Enter sends \r, \n or \r\n,
// Backspace 0x7F)
PX_COLD static int headless_rx(void) {
    PX_BSS static char last;
    while (inb(COM1 + 5) & 1) {
        char c = (char)inb(COM1), prev = last;
        last = c;
        if (c == '\n' && prev == '\r') continue;   // \r\n: one Enter
        if (c == '\r') c = '\n';
        else if (c == 0x7F) c = '\b';
        if (c == 0x1D) { handle_attention(); continue; }            // Ctrl-]: like F12
        if (consent_asking && consent_key(c)) continue;             // stage 55: a question is up
        if ((px_dev_focus & 1) && handle_key_in(c)) continue;       // a program has the keys
        users_key(c);                                               // accounts first (stage 53)
    }
    terminal_headless_flush();   // the key's echo, or a prompt after a command
    return 0;
}

// Interrupts from the serial port, once the interrupt table is up
PX_COLD void headless_input_init(void) {
    if (!px_headless) return;
    while (inb(COM1 + 5) & 1) (void)inb(COM1);   // drop what the loader left
    outb(COM1 + 1, 0x01);                        // interrupt on received data
    if (!idt_route_pic(4, headless_rx)) {
        write_serial(PX_STR("[HEADLESS] Could not route the serial interrupt; no input\n"));
        return;
    }
    write_serial(PX_STR("[HEADLESS] No screen: the shell is on this serial line.\n"));
}
