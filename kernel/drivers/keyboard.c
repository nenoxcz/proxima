#include <stdint.h>
#include "io.h"
#include "serial.h"
#include "mouse.h"
#include "keyboard.h"
#include "terminal.h"
#include "handle.h"

// --- PS/2 Keyboard Driver (scancode set 1, US layout) ---
// The 8042 translates the keyboard to set 1 by default, which is what
// QEMU and most firmware hand over.

static const char kbd_map[128] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','=','\b',
    '\t','q','w','e','r','t','y','u','i','o','p','[',']','\n',
    0, 'a','s','d','f','g','h','j','k','l',';','\'','`',
    0, '\\','z','x','c','v','b','n','m',',','.','/', 0,
    '*', 0, ' ',
};

static const char kbd_map_shift[128] = {
    0, 27, '!','@','#','$','%','^','&','*','(',')','_','+','\b',
    '\t','Q','W','E','R','T','Y','U','I','O','P','{','}','\n',
    0, 'A','S','D','F','G','H','J','K','L',':','"','~',
    0, '|','Z','X','C','V','B','N','M','<','>','?', 0,
    '*', 0, ' ',
};

static int kbd_shift = 0;
static int kbd_caps = 0;
static int kbd_extended = 0;

void keyboard_handler_byte(uint8_t sc) {
    if (sc == 0xE0) { kbd_extended = 1; return; }
    if (kbd_extended) { kbd_extended = 0; return; } // arrows etc. not handled yet

    if (sc == 0x2A || sc == 0x36) { kbd_shift = 1; return; }  // shift down
    if (sc == 0xAA || sc == 0xB6) { kbd_shift = 0; return; }  // shift up
    if (sc == 0x3A) { kbd_caps = !kbd_caps; return; }         // caps lock
    if (sc & 0x80) return;                                     // key release

    char c = kbd_shift ? kbd_map_shift[sc] : kbd_map[sc];
    if (!c || c == 27) { if (sc == 0x58) handle_attention_desk(); return; }   // F12: keys back to the console (stage 49; 68: and the screen)
    if (kbd_caps && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) c ^= 0x20;
    handle_key_route(c);        // to the terminal, or to a program that has the keys (stage 49)
}

void keyboard_init(void) {
    // Make sure IRQ1 is enabled in the 8042 configuration byte
    mouse_wait(1);
    outb(0x64, 0x20);
    mouse_wait(0);
    uint8_t cfg = inb(0x60) | 0x01;
    mouse_wait(1);
    outb(0x64, 0x60);
    mouse_wait(1);
    outb(0x60, cfg);

    // Drop anything left over in the output buffer
    for (int i = 0; i < 16 && (inb(0x64) & 1); i++) (void)inb(0x60);

    write_serial("[Keyboard] PS/2 Keyboard initialized.\n");
}
