#include <stdint.h>
#include "io.h"
#include "serial.h"
#include "mouse.h"
#include "keyboard.h"
#include "pxdesk.h"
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
static int kbd_ctrl;

static uint8_t shortcut(unsigned sc) {
    switch (kbd_map[sc]) {
    case 'a':return PXK_CTRL_A; case 'c':return PXK_CTRL_C;
    case 'v':return PXK_CTRL_V; case 'x':return PXK_CTRL_X;
    case 'n':return PXK_CTRL_N; case 's':return PXK_CTRL_S;
    case 'f':return PXK_CTRL_F; case 'k':return PXK_CTRL_K;
    case 'z':return kbd_shift?PXK_CTRL_Y:PXK_CTRL_Z; case 'y':return PXK_CTRL_Y;
    case 'm':return PXK_CTRL_M; case 'w':return PXK_CTRL_W;
    case 'l':return PXK_CTRL_L; case ' ':return PXK_CTRL_SPACE;
    case '\n':return PXK_CTRL_ENTER;
    case '\t':return kbd_shift?PXK_CTRL_SHIFT_TAB:PXK_CTRL_TAB;
    default:return 0;
    }
}

__attribute__((always_inline)) void keyboard_handler_byte(uint8_t sc) {   // stage 73: as the compiler had it, inside the interrupt handler

    if (sc == 0xE0) { kbd_extended = 1; return; }
    int extended=kbd_extended;
    kbd_extended=0;
    if ((sc&0x7f)==0x1d) {
        int side=extended?2:1;
        if (sc&0x80) kbd_ctrl&=~side; else kbd_ctrl|=side;
        return;
    }
    if (extended) {
        uint8_t code;
        switch(sc) {
        case 0x4b: code=kbd_shift?PXK_SHIFT_LEFT:PXK_LEFT; break;
        case 0x4d: code=kbd_shift?PXK_SHIFT_RIGHT:PXK_RIGHT; break;
        case 0x48: code=kbd_shift?PXK_SHIFT_UP:PXK_UP; break;
        case 0x50: code=kbd_shift?PXK_SHIFT_DOWN:PXK_DOWN; break;
        case 0x47: code=PXK_HOME; break;
        case 0x4f: code=PXK_END; break;
        case 0x53: code=PXK_DELETE; break;
        case 0x49: code=PXK_PAGE_UP; break;
        case 0x51: code=PXK_PAGE_DOWN; break;
        case 0x1c: code=kbd_ctrl?PXK_CTRL_ENTER:'\n'; break;
        case 0x35: code='/'; break;
        default: return;
        }
        handle_desktop_key(code);
        return;
    }
    if (sc == 0x2A || sc == 0x36) { kbd_shift |= sc==0x2a ? 1 : 2; return; }
    if (sc == 0xAA || sc == 0xB6) { kbd_shift &= ~(sc==0xaa ? 1 : 2); return; }
    if (sc == 0x3A) { kbd_caps = !kbd_caps; return; }         // caps lock
    if (sc & 0x80) return;                                     // key release

    if (sc==0x58) { handle_attention_desk(); return; }
    if (sc==1) { handle_desktop_key(27); return; }
    if (kbd_ctrl && handle_desktop_key(shortcut(sc))) return;
    char c = kbd_shift ? kbd_map_shift[sc] : kbd_map[sc];
    if (!c) return;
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
