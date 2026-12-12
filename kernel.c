#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "limine.h"

// Ensure Limine knows we support its base revision (version 3)
__attribute__((used, section(".limine_reqs")))
static volatile LIMINE_BASE_REVISION(3);

// Request the Framebuffer from Limine
__attribute__((used, section(".limine_reqs")))
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST,
    .revision = 0
};

// Request the Memory Map from Limine
__attribute__((used, section(".limine_reqs")))
static volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST,
    .revision = 0
};

// --- Serial Debugging (COM1) ---
#define COM1 0x3F8

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outl(uint16_t port, uint32_t val) {
    __asm__ volatile ("outl %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint32_t inl(uint16_t port) {
    uint32_t ret;
    __asm__ volatile ("inl %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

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
    for (size_t i = 0; str[i] != '\0'; i++) {
        if (str[i] == '\n') {
            write_serial_char('\r');
        }
        write_serial_char(str[i]);
    }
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

// --- Basic 8x8 Font Data (ASCII 32 - 126) ---
static const uint8_t font8x8[96][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // U+0020 (space)
    {0x18,0x3c,0x3c,0x18,0x18,0x00,0x18,0x00}, // U+0021 (!)
    {0x6c,0x6c,0x6c,0x00,0x00,0x00,0x00,0x00}, // U+0022 (")
    {0x36,0x36,0x7f,0x36,0x7f,0x36,0x36,0x00}, // U+0023 (#)
    {0x0c,0x3e,0x03,0x1e,0x30,0x1f,0x0c,0x00}, // U+0024 ($)
    {0x00,0x66,0x66,0x0c,0x18,0x33,0x33,0x00}, // U+0025 (%)
    {0x3c,0x66,0x3c,0x38,0x67,0x66,0x3f,0x00}, // U+0026 (&)
    {0x06,0x0c,0x18,0x00,0x00,0x00,0x00,0x00}, // U+0027 (')
    {0x0c,0x18,0x30,0x30,0x30,0x18,0x0c,0x00}, // U+0028 (()
    {0x30,0x18,0x0c,0x0c,0x0c,0x18,0x30,0x00}, // U+0029 ())
    {0x00,0x66,0x3c,0xff,0x3c,0x66,0x00,0x00}, // U+002A (*)
    {0x00,0x18,0x18,0x7e,0x18,0x18,0x00,0x00}, // U+002B (+)
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, // U+002C (,)
    {0x00,0x00,0x00,0x7e,0x00,0x00,0x00,0x00}, // U+002D (-)
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, // U+002E (.)
    {0x03,0x06,0x0c,0x18,0x30,0x60,0x40,0x00}, // U+002F (/)
    {0x3e,0x63,0x63,0x63,0x63,0x63,0x3e,0x00}, // U+0030 (0)
    {0x0c,0x1c,0x0c,0x0c,0x0c,0x0c,0x3e,0x00}, // U+0031 (1)
    {0x3e,0x63,0x06,0x1c,0x30,0x60,0x7f,0x00}, // U+0032 (2)
    {0x3e,0x63,0x06,0x1c,0x06,0x63,0x3e,0x00}, // U+0033 (3)
    {0x06,0x0e,0x1e,0x36,0x7f,0x06,0x06,0x00}, // U+0034 (4)
    {0x7f,0x60,0x7e,0x03,0x03,0x63,0x3e,0x00}, // U+0035 (5)
    {0x1e,0x30,0x60,0x7e,0x63,0x63,0x3e,0x00}, // U+0036 (6)
    {0x7f,0x03,0x06,0x0c,0x18,0x18,0x18,0x00}, // U+0037 (7)
    {0x3e,0x63,0x63,0x3e,0x63,0x63,0x3e,0x00}, // U+0038 (8)
    {0x3e,0x63,0x63,0x7f,0x03,0x06,0x3c,0x00}, // U+0039 (9)
    {0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00}, // U+003A (:)
    {0x00,0x18,0x18,0x00,0x18,0x18,0x30,0x00}, // U+003B (;)
    {0x06,0x0c,0x18,0x30,0x18,0x0c,0x06,0x00}, // U+003C (<)
    {0x00,0x7e,0x00,0x7e,0x00,0x00,0x00,0x00}, // U+003D (=)
    {0x60,0x30,0x18,0x0c,0x18,0x30,0x60,0x00}, // U+003E (>)
    {0x3e,0x63,0x06,0x0c,0x18,0x00,0x18,0x00}, // U+003F (?)
    {0x3e,0x63,0x6f,0x6b,0x6b,0x60,0x3e,0x00}, // U+0040 (@)
    {0x18,0x3c,0x66,0x66,0x7e,0x66,0x66,0x00}, // U+0041 (A)
    {0x7e,0x33,0x33,0x3e,0x33,0x33,0x7e,0x00}, // U+0042 (B)
    {0x1e,0x33,0x30,0x30,0x30,0x33,0x1e,0x00}, // U+0043 (C)
    {0x7c,0x36,0x33,0x33,0x33,0x36,0x7c,0x00}, // U+0044 (D)
    {0x7f,0x30,0x30,0x3e,0x30,0x30,0x7f,0x00}, // U+0045 (E)
    {0x7f,0x30,0x30,0x3e,0x30,0x30,0x30,0x00}, // U+0046 (F)
    {0x1e,0x33,0x30,0x37,0x33,0x33,0x1f,0x00}, // U+0047 (G)
    {0x66,0x66,0x66,0x7e,0x66,0x66,0x66,0x00}, // U+0048 (H)
    {0x3e,0x0c,0x0c,0x0c,0x0c,0x0c,0x3e,0x00}, // U+0049 (I)
    {0x1f,0x06,0x06,0x06,0x06,0x66,0x3c,0x00}, // U+004A (J)
    {0x66,0x6c,0x78,0x70,0x78,0x6c,0x66,0x00}, // U+004B (K)
    {0x30,0x30,0x30,0x30,0x30,0x30,0x7f,0x00}, // U+004C (L)
    {0x63,0x77,0x7f,0x6b,0x63,0x63,0x63,0x00}, // U+004D (M)
    {0x66,0x6e,0x7e,0x76,0x66,0x66,0x66,0x00}, // U+004E (N)
    {0x3c,0x66,0x66,0x66,0x66,0x66,0x3c,0x00}, // U+004F (O)
    {0x7e,0x63,0x63,0x7e,0x30,0x30,0x30,0x00}, // U+0050 (P)
    {0x3c,0x66,0x66,0x66,0x66,0x6e,0x3c,0x02}, // U+0051 (Q)
    {0x7e,0x63,0x63,0x7e,0x78,0x6c,0x66,0x00}, // U+0052 (R)
    {0x3e,0x63,0x30,0x1c,0x06,0x63,0x3e,0x00}, // U+0053 (S)
    {0x7e,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, // U+0054 (T)
    {0x66,0x66,0x66,0x66,0x66,0x66,0x3c,0x00}, // U+0055 (U)
    {0x66,0x66,0x66,0x66,0x66,0x3c,0x18,0x00}, // U+0056 (V)
    {0x63,0x63,0x63,0x6b,0x7f,0x77,0x63,0x00}, // U+0057 (W)
    {0x66,0x66,0x3c,0x18,0x3c,0x66,0x66,0x00}, // U+0058 (X)
    {0x66,0x66,0x66,0x3c,0x0c,0x0c,0x0c,0x00}, // U+0059 (Y)
    {0x7f,0x06,0x0c,0x18,0x30,0x60,0x7f,0x00}, // U+005A (Z)
    {0x3c,0x30,0x30,0x30,0x30,0x30,0x3c,0x00}, // U+005B ([)
    {0x40,0x60,0x30,0x18,0x0c,0x06,0x03,0x00}, // U+005C (\)
    {0x3c,0x0c,0x0c,0x0c,0x0c,0x0c,0x3c,0x00}, // U+005D (])
    {0x08,0x1c,0x36,0x63,0x00,0x00,0x00,0x00}, // U+005E (^)
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff}, // U+005F (_)
    {0x18,0x18,0x0c,0x00,0x00,0x00,0x00,0x00}, // U+0060 (`)
    {0x00,0x00,0x3c,0x06,0x3e,0x66,0x3b,0x00}, // U+0061 (a)
    {0x30,0x30,0x3e,0x33,0x33,0x33,0x3e,0x00}, // U+0062 (b)
    {0x00,0x00,0x1e,0x33,0x30,0x33,0x1e,0x00}, // U+0063 (c)
    {0x06,0x06,0x3e,0x66,0x66,0x66,0x3d,0x00}, // U+0064 (d)
    {0x00,0x00,0x3e,0x66,0x7f,0x60,0x3e,0x00}, // U+0065 (e)
    {0x1c,0x36,0x30,0x78,0x30,0x30,0x30,0x00}, // U+0066 (f)
    {0x00,0x00,0x3b,0x66,0x66,0x3e,0x06,0x3c}, // U+0067 (g)
    {0x30,0x30,0x3e,0x33,0x33,0x33,0x33,0x00}, // U+0068 (h)
    {0x0c,0x00,0x0c,0x0c,0x0c,0x0c,0x3e,0x00}, // U+0069 (i)
    {0x06,0x00,0x06,0x06,0x06,0x06,0x66,0x3c}, // U+006A (j)
    {0x30,0x30,0x36,0x3c,0x38,0x3c,0x36,0x00}, // U+006B (k)
    {0x1c,0x0c,0x0c,0x0c,0x0c,0x0c,0x3e,0x00}, // U+006C (l)
    {0x00,0x00,0x33,0x7f,0x6b,0x63,0x63,0x00}, // U+006D (m)
    {0x00,0x00,0x3e,0x33,0x33,0x33,0x33,0x00}, // U+006E (n)
    {0x00,0x00,0x3e,0x66,0x66,0x66,0x3e,0x00}, // U+006F (o)
    {0x00,0x00,0x3e,0x33,0x33,0x3e,0x30,0x30}, // U+0070 (p)
    {0x00,0x00,0x3d,0x66,0x66,0x3e,0x06,0x06}, // U+0071 (q)
    {0x00,0x00,0x36,0x3c,0x30,0x30,0x30,0x00}, // U+0072 (r)
    {0x00,0x00,0x3e,0x60,0x3c,0x06,0x7c,0x00}, // U+0073 (s)
    {0x18,0x18,0x7e,0x18,0x18,0x18,0x0d,0x00}, // U+0074 (t)
    {0x00,0x00,0x66,0x66,0x66,0x66,0x3b,0x00}, // U+0075 (u)
    {0x00,0x00,0x66,0x66,0x66,0x3c,0x18,0x00}, // U+0076 (v)
    {0x00,0x00,0x63,0x6b,0x7f,0x3e,0x1c,0x00}, // U+0077 (w)
    {0x00,0x00,0x66,0x3c,0x18,0x3c,0x66,0x00}, // U+0078 (x)
    {0x00,0x00,0x66,0x66,0x66,0x3e,0x06,0x3c}, // U+0079 (y)
    {0x00,0x00,0x7e,0x0c,0x18,0x30,0x7e,0x00}, // U+007A (z)
    {0x0c,0x18,0x18,0x30,0x18,0x18,0x0c,0x00}, // U+007B ({)
    {0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, // U+007C (|)
    {0x30,0x18,0x18,0x0c,0x18,0x18,0x30,0x00}, // U+007D (})
    {0x00,0x00,0x3a,0x5c,0x00,0x00,0x00,0x00}, // U+007E (~)
    {0x00,0x00,0xff,0xff,0xff,0xff,0xff,0x00}  // U+007F (rubout/box)
};

// --- GOP Framebuffer Graphics Output ---
static volatile struct limine_framebuffer *fb = NULL;
static uint32_t* backbuffer = NULL;
static int mouse_x = 100;
static int mouse_y = 100;

void draw_pixel(uint32_t x, uint32_t y, uint32_t color) {
    if (!fb || x >= fb->width || y >= fb->height) return;
    uint32_t *dest = backbuffer ? backbuffer : (uint32_t *)fb->address;
    size_t index = y * (fb->pitch / 4) + x;
    dest[index] = color;
}

void draw_char(char c, uint32_t start_x, uint32_t start_y, uint32_t color, uint32_t scale) {
    if (c < 32 || c > 127) c = 127;
    uint8_t idx = c - 32;
    for (int row = 0; row < 8; row++) {
        uint8_t row_data = font8x8[idx][row];
        for (int col = 0; col < 8; col++) {
            if (row_data & (1 << (7 - col))) {
                for (uint32_t sy = 0; sy < scale; sy++) {
                    for (uint32_t sx = 0; sx < scale; sx++) {
                        draw_pixel(start_x + col * scale + sx, start_y + row * scale + sy, color);
                    }
                }
            }
        }
    }
}

void clear_screen(uint32_t color) {
    if (!fb) return;
    uint32_t *fb_ptr = (uint32_t *)fb->address;
    size_t total_pixels = (fb->pitch / 4) * fb->height;
    for (size_t i = 0; i < total_pixels; i++) {
        fb_ptr[i] = color;
    }
}

void draw_gradient_bar(uint32_t start_x, uint32_t start_y, uint32_t width, uint32_t height) {
    for (uint32_t x = 0; x < width; x++) {
        uint8_t r = 0x00 + ((0x4f - 0x00) * x) / width;
        uint8_t g = 0xf2 - ((0xf2 - 0xac) * x) / width;
        uint8_t b = 0xfe;
        uint32_t color = (r << 16) | (g << 8) | b;
        for (uint32_t y = 0; y < height; y++) {
            draw_pixel(start_x + x, start_y + y, color);
        }
    }
}

// --- Scrolling Terminal Console & printk ---
static uint32_t term_x = 0;
static uint32_t term_y = 6;
static const uint32_t scale = 2; // 16x16 characters
static const uint32_t char_width = 8 * 2;
static const uint32_t char_height = 8 * 2;
static const uint32_t text_color = 0xFFFFFF;
static const uint32_t bg_color = 0x0B0F19;

void term_clear() {
    clear_screen(bg_color);
    draw_gradient_bar(0, 0, fb ? fb->width : 0, 6);
    term_x = 0;
    term_y = 12;
}

void term_scroll() {
    if (!fb) return;
    uint32_t* fb_ptr = (uint32_t*)fb->address;
    size_t pitch_words = fb->pitch / 4;
    
    // Copy rows up
    for (size_t y = 12 + char_height; y < fb->height; y++) {
        for (size_t x = 0; x < fb->width; x++) {
            fb_ptr[(y - char_height) * pitch_words + x] = fb_ptr[y * pitch_words + x];
        }
    }
    
    // Clear bottom row
    for (size_t y = fb->height - char_height; y < fb->height; y++) {
        for (size_t x = 0; x < fb->width; x++) {
            fb_ptr[y * pitch_words + x] = bg_color;
        }
    }
    term_y -= char_height;
}

void term_putc(char c) {
    if (!fb) return;
    if (c == '\n') {
        term_x = 0;
        term_y += char_height;
        if (term_y >= fb->height - char_height) {
            term_scroll();
        }
        return;
    }
    if (c == '\r') {
        term_x = 0;
        return;
    }
    
    draw_char(c, term_x, term_y, text_color, scale);
    term_x += char_width + 1;
    
    if (term_x >= fb->width - char_width) {
        term_x = 0;
        term_y += char_height;
        if (term_y >= fb->height - char_height) {
            term_scroll();
        }
    }
}

void term_puts(const char* s) {
    for (size_t i = 0; s[i] != '\0'; i++) {
        term_putc(s[i]);
    }
}

void print_num(uint64_t num, int base, int sign) {
    char buf[32];
    int i = 0;
    
    if (sign && (int64_t)num < 0) {
        term_putc('-');
        num = -(int64_t)num;
    }
    
    do {
        uint64_t rem = num % base;
        buf[i++] = (rem < 10) ? ('0' + rem) : ('a' + rem - 10);
        num /= base;
    } while (num > 0);
    
    while (i > 0) {
        term_putc(buf[--i]);
    }
}

void printk(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    
    for (size_t i = 0; fmt[i] != '\0'; i++) {
        if (fmt[i] == '%') {
            i++;
            if (fmt[i] == '\0') break;
            
            switch (fmt[i]) {
                case 's': {
                    const char* s = va_arg(args, const char*);
                    term_puts(s ? s : "(null)");
                    break;
                }
                case 'd': {
                    int d = va_arg(args, int);
                    print_num(d, 10, 1);
                    break;
                }
                case 'u': {
                    unsigned int u = va_arg(args, unsigned int);
                    print_num(u, 10, 0);
                    break;
                }
                case 'x': {
                    unsigned int x = va_arg(args, unsigned int);
                    print_num(x, 16, 0);
                    break;
                }
                case 'p': {
                    uintptr_t p = va_arg(args, uintptr_t);
                    term_puts("0x");
                    print_num(p, 16, 0);
                    break;
                }
                case '%': {
                    term_putc('%');
                    break;
                }
                default:
                    term_putc('%');
                    term_putc(fmt[i]);
                    break;
            }
        } else {
            term_putc(fmt[i]);
        }
    }
    va_end(args);
}

// --- Physical Memory Manager (PMM) ---
#define PAGE_SIZE 4096
#define BOOTLOADER_OFFSET 0xffffffff80000000ULL
#define HHDM_OFFSET       0xffff800000000000ULL
static uint64_t phys_mem_offset = BOOTLOADER_OFFSET;
static uint8_t* pmm_bitmap = NULL;
static size_t pmm_total_pages = 0;
static size_t pmm_free_pages = 0;
static size_t pmm_bitmap_size = 0;

void bitmap_set(size_t index) {
    pmm_bitmap[index / 8] |= (1 << (index % 8));
}

void* memcpy(void* dest, const void* src, size_t n) {
    uint64_t d = (uint64_t)dest;
    uint64_t s = (uint64_t)src;
    if ((d & 7) == 0 && (s & 7) == 0) {
        size_t qwords = n / 8;
        size_t bytes = n % 8;
        __asm__ volatile(
            "rep movsq\n\t"
            : "+D"(d), "+S"(s), "+c"(qwords)
            :
            : "memory"
        );
        if (bytes > 0) {
            __asm__ volatile(
                "rep movsb\n\t"
                : "+D"(d), "+S"(s), "+c"(bytes)
                :
                : "memory"
            );
        }
    } else {
        __asm__ volatile(
            "rep movsb\n\t"
            : "+D"(d), "+S"(s), "+c"(n)
            :
            : "memory"
        );
    }
    return dest;
}

void* memset(void* dest, int val, size_t n) {
    uint64_t d = (uint64_t)dest;
    uint64_t v = (uint8_t)val;
    uint64_t v64 = v | (v << 8) | (v << 16) | (v << 24) | (v << 32) | (v << 40) | (v << 48) | (v << 56);
    if ((d & 7) == 0) {
        size_t qwords = n / 8;
        size_t bytes = n % 8;
        __asm__ volatile(
            "rep stosq\n\t"
            : "+D"(d), "+c"(qwords)
            : "a"(v64)
            : "memory"
        );
        if (bytes > 0) {
            __asm__ volatile(
                "rep stosb\n\t"
                : "+D"(d), "+c"(bytes)
                : "a"(val)
                : "memory"
            );
        }
    } else {
        __asm__ volatile(
            "rep stosb\n\t"
            : "+D"(d), "+c"(n)
            : "a"(val)
            : "memory"
        );
    }
    return dest;
}

void bitmap_clear(size_t index) {
    pmm_bitmap[index / 8] &= ~(1 << (index % 8));
}

int bitmap_test(size_t index) {
    return (pmm_bitmap[index / 8] & (1 << (index % 8))) != 0;
}

void pmm_init(struct limine_memmap_response* response) {
    uint64_t max_addr = 0;
    for (uint64_t i = 0; i < response->entry_count; i++) {
        struct limine_memmap_entry* entry = response->entries[i];
        uint64_t end_addr = entry->base + entry->length;
        if (end_addr > max_addr) {
            max_addr = end_addr;
        }
    }
    
    pmm_total_pages = max_addr / PAGE_SIZE;
    pmm_bitmap_size = (pmm_total_pages + 7) / 8;
    
    uint64_t bitmap_phys = 0;
    for (uint64_t i = 0; i < response->entry_count; i++) {
        struct limine_memmap_entry* entry = response->entries[i];
        if (entry->type == LIMINE_MEMMAP_USABLE && entry->length >= pmm_bitmap_size) {
            bitmap_phys = entry->base;
            entry->base += pmm_bitmap_size;
            entry->length -= pmm_bitmap_size;
            break;
        }
    }
    
    if (bitmap_phys == 0) {
        write_serial("[PMM] [ERROR] Failed to allocate memory for PMM bitmap!\n");
        return;
    }
    
    // Use BOOTLOADER_OFFSET early on to initialize
    pmm_bitmap = (uint8_t*)(bitmap_phys + phys_mem_offset);
    
    for (size_t i = 0; i < pmm_bitmap_size; i++) {
        pmm_bitmap[i] = 0xFF;
    }
    
    pmm_free_pages = 0;
    for (uint64_t i = 0; i < response->entry_count; i++) {
        struct limine_memmap_entry* entry = response->entries[i];
        if (entry->type == LIMINE_MEMMAP_USABLE) {
            size_t start_page = entry->base / PAGE_SIZE;
            size_t page_count = entry->length / PAGE_SIZE;
            for (size_t p = 0; p < page_count; p++) {
                bitmap_clear(start_page + p);
                pmm_free_pages++;
            }
        }
    }
    // Prevent first 8MB (0x0 to 0x800000) from ever being allocated.
    // This protects Page 0 (NULL safety), Low Memory, and the Kernel itself.
    uint64_t reserve_pages = 0x800000 / PAGE_SIZE; // 2048 pages (8MB)
    for (size_t p = 0; p < reserve_pages; p++) {
        if (!bitmap_test(p)) {
            bitmap_set(p);
            pmm_free_pages--;
        }
    }
    
    write_serial("[PMM] Initialized physical bitmap allocator.\n");
}

static size_t pmm_last_allocated_index = 0;

void* pmm_alloc_page() {
    size_t start = pmm_last_allocated_index;
    for (size_t i = 0; i < pmm_total_pages; i++) {
        size_t idx = (start + i) % pmm_total_pages;
        if (!bitmap_test(idx)) {
            bitmap_set(idx);
            pmm_free_pages--;
            pmm_last_allocated_index = idx;
            return (void*)(idx * PAGE_SIZE);
        }
    }
    return NULL;
}

void pmm_free_page(void* addr) {
    size_t index = (size_t)addr / PAGE_SIZE;
    if (index < pmm_total_pages) {
        bitmap_clear(index);
        pmm_free_pages++;
    }
}

// --- Virtual Memory Manager (VMM) ---
#define PTE_PRESENT (1ULL << 0)
#define PTE_WRITE   (1ULL << 1)
#define PTE_USER    (1ULL << 2)
#define PTE_HUGE    (1ULL << 7)


uint64_t* vmm_get_next_level(uint64_t* table, uint64_t index, int allocate) {
    if (table[index] & PTE_PRESENT) {
        uint64_t phys = table[index] & ~0xFFFULL;
        return (uint64_t*)(phys + phys_mem_offset);
    }
    if (!allocate) return NULL;
    
    void* page = pmm_alloc_page();
    if (!page) return NULL;
    
    uint64_t* virt = (uint64_t*)((uint64_t)page + phys_mem_offset);
    for (int i = 0; i < 512; i++) virt[i] = 0;
    
    table[index] = ((uint64_t)page) | PTE_PRESENT | PTE_WRITE | PTE_USER;
    return virt;
}

void vmm_map_page(uint64_t* pml4, uint64_t virt, uint64_t phys, uint64_t flags) {
    uint64_t pml4_idx = (virt >> 39) & 0x1FF;
    uint64_t pdpt_idx = (virt >> 30) & 0x1FF;
    uint64_t pd_idx   = (virt >> 21) & 0x1FF;
    uint64_t pt_idx   = (virt >> 12) & 0x1FF;
    
    uint64_t* pdpt = vmm_get_next_level(pml4, pml4_idx, 1);
    uint64_t* pd   = vmm_get_next_level(pdpt, pdpt_idx, 1);
    
    if (flags & PTE_HUGE) {
        pd[pd_idx] = phys | flags;
        return;
    }
    
    uint64_t* pt = vmm_get_next_level(pd, pd_idx, 1);
    pt[pt_idx] = phys | flags;
}

uint64_t* volatile kernel_pml4 = NULL;

void vmm_init() {
    void* pml4_page = pmm_alloc_page();
    kernel_pml4 = (uint64_t*)((uint64_t)pml4_page + phys_mem_offset);
    for (int i = 0; i < 512; i++) kernel_pml4[i] = 0;
    
    // 2. Map Higher-Half Direct Map (HHDM)
    for (uint64_t addr = 0; addr < 0x100000000ULL; addr += 0x200000) {
        vmm_map_page(kernel_pml4, HHDM_OFFSET + addr, addr, PTE_PRESENT | PTE_WRITE | PTE_HUGE);
    }
    
    // 3. Map kernel text & data (and bootloader-allocated stack)
    for (uint64_t addr = 0; addr < 0x80000000ULL; addr += 0x200000) {
        vmm_map_page(kernel_pml4, 0xffffffff80000000ULL + addr, addr, PTE_PRESENT | PTE_WRITE | PTE_HUGE);
    }
    
    // 4. Map the GOP framebuffer base
    if (fb) {
        uint64_t fb_virt = (uint64_t)fb->address;
        uint64_t fb_phys = 0;
        if (fb_virt >= HHDM_OFFSET) {
            fb_phys = fb_virt - HHDM_OFFSET;
        } else if (fb_virt >= BOOTLOADER_OFFSET) {
            fb_phys = fb_virt - BOOTLOADER_OFFSET;
        } else {
            fb_phys = fb_virt;
        }
        uint64_t fb_size = fb->pitch * fb->height;
        for (uint64_t offset = 0; offset < fb_size; offset += 0x200000) {
            vmm_map_page(kernel_pml4, fb_virt + offset, fb_phys + offset, PTE_PRESENT | PTE_WRITE | PTE_HUGE);
        }
    }
    
    // Swap CR3 to new page table
    __asm__ volatile("mov %0, %%cr3" : : "r"((uint64_t)pml4_page));
    
    // Switch physical memory offset to HHDM
    phys_mem_offset = HHDM_OFFSET;
    pmm_bitmap = (uint8_t*)((uint64_t)pmm_bitmap - BOOTLOADER_OFFSET + HHDM_OFFSET);
    kernel_pml4 = (uint64_t*)((uint64_t)kernel_pml4 - BOOTLOADER_OFFSET + HHDM_OFFSET);
    
    write_serial("[VMM] Page tables swapped successfully and HHDM mapped.\n");
}

// --- Kernel Heap Allocator (Free-List Allocator) ---
#define KERNEL_HEAP_START 0xffff900000000000ULL
#define KERNEL_HEAP_INITIAL_PAGES 64 // 256 KB

typedef struct heap_block {
    size_t size;               // size of data portion (excluding metadata)
    int is_free;               // status flag
    int padding;               // alignment padding
    struct heap_block* next;   // next block in list
    uint64_t reserved;         // pad block struct size to 32 bytes
} heap_block_t;

static heap_block_t* heap_start = NULL;

void kheap_init() {
    // Map initial physical pages to virtual heap region
    for (uint64_t i = 0; i < KERNEL_HEAP_INITIAL_PAGES; i++) {
        void* phys = pmm_alloc_page();
        if (!phys) {
            write_serial("[Heap] [ERROR] Failed to allocate physical page for heap!\n");
            return;
        }
        vmm_map_page(kernel_pml4, KERNEL_HEAP_START + i * PAGE_SIZE, (uint64_t)phys, PTE_PRESENT | PTE_WRITE);
    }
    
    heap_start = (heap_block_t*)KERNEL_HEAP_START;
    heap_start->size = (KERNEL_HEAP_INITIAL_PAGES * PAGE_SIZE) - sizeof(heap_block_t);
    heap_start->is_free = 1;
    heap_start->next = NULL;
    
    write_serial("[Heap] Initialized kernel heap allocator.\n");
}

void* kmalloc(size_t size) {
    if (size == 0) return NULL;
    
    // Align to 16-byte boundary
    size = (size + 15) & ~15;
    
    heap_block_t* curr = heap_start;
    while (curr != NULL) {
        if (curr->is_free && curr->size >= size) {
            // Check if block can be split
            if (curr->size >= size + sizeof(heap_block_t) + 16) {
                heap_block_t* new_block = (heap_block_t*)((uintptr_t)curr + sizeof(heap_block_t) + size);
                new_block->size = curr->size - size - sizeof(heap_block_t);
                new_block->is_free = 1;
                new_block->next = curr->next;
                
                curr->size = size;
                curr->is_free = 0;
                curr->next = new_block;
            } else {
                curr->is_free = 0;
            }
            return (void*)((uintptr_t)curr + sizeof(heap_block_t));
        }
        curr = curr->next;
    }
    
    write_serial("[Heap] [WARNING] Kernel heap exhausted! Growing heap...\n");
    
    // Calculate required memory growth
    size_t required_space = size + sizeof(heap_block_t);
    size_t pages_needed = (required_space + PAGE_SIZE - 1) / PAGE_SIZE;
    
    // Find last block in heap
    heap_block_t* last = heap_start;
    while (last->next != NULL) {
        last = last->next;
    }
    
    // Address for the grown heap block
    uintptr_t grow_start_virt = (uintptr_t)last + sizeof(heap_block_t) + last->size;
    grow_start_virt = (grow_start_virt + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    
    for (size_t i = 0; i < pages_needed; i++) {
        void* phys = pmm_alloc_page();
        if (!phys) {
            write_serial("[Heap] [ERROR] Failed to allocate physical page for heap expansion!\n");
            return NULL;
        }
        vmm_map_page(kernel_pml4, grow_start_virt + i * PAGE_SIZE, (uint64_t)phys, PTE_PRESENT | PTE_WRITE);
    }
    
    heap_block_t* new_block = (heap_block_t*)grow_start_virt;
    new_block->size = (pages_needed * PAGE_SIZE) - sizeof(heap_block_t);
    new_block->is_free = 1;
    new_block->next = NULL;
    
    last->next = new_block;
    
    return kmalloc(size);
}

void kfree(void* ptr) {
    if (!ptr) return;
    
    heap_block_t* block = (heap_block_t*)((uintptr_t)ptr - sizeof(heap_block_t));
    block->is_free = 1;
    
    // Coalesce adjacent free blocks
    heap_block_t* curr = heap_start;
    while (curr != NULL) {
        while (curr->is_free && curr->next != NULL && curr->next->is_free) {
            if ((uintptr_t)curr + sizeof(heap_block_t) + curr->size == (uintptr_t)curr->next) {
                curr->size += sizeof(heap_block_t) + curr->next->size;
                curr->next = curr->next->next;
            } else {
                break;
            }
        }
        curr = curr->next;
    }
}

// --- PCI Scan & AHCI SATA Disk Driver ---
uint32_t pci_read_config(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t address = ((uint32_t)bus << 16) |
                       ((uint32_t)slot << 11) |
                       ((uint32_t)func << 8) |
                       (offset & 0xFC) |
                       0x80000000;
    outl(0xCF8, address);
    return inl(0xCFC);
}

struct pci_device {
    uint8_t bus;
    uint8_t slot;
    uint8_t func;
    uint16_t vendor;
    uint16_t device;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t prog_if;
    uint32_t bar5;
};

static struct pci_device ahci_dev;
static int ahci_found = 0;

void pci_scan() {
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            for (int func = 0; func < 8; func++) {
                uint32_t reg0 = pci_read_config(bus, slot, func, 0x00);
                uint16_t vendor = reg0 & 0xFFFF;
                if (vendor == 0xFFFF) {
                    if (func == 0) break;
                    continue;
                }
                
                uint32_t reg8 = pci_read_config(bus, slot, func, 0x08);
                uint8_t class_code = (reg8 >> 24) & 0xFF;
                uint8_t subclass = (reg8 >> 16) & 0xFF;
                uint8_t prog_if = (reg8 >> 8) & 0xFF;
                
                if (class_code == 0x01 && subclass == 0x06 && prog_if == 0x01) {
                    ahci_dev.bus = bus;
                    ahci_dev.slot = slot;
                    ahci_dev.func = func;
                    ahci_dev.vendor = vendor;
                    ahci_dev.device = (reg0 >> 16) & 0xFFFF;
                    ahci_dev.class_code = class_code;
                    ahci_dev.subclass = subclass;
                    ahci_dev.prog_if = prog_if;
                    ahci_dev.bar5 = pci_read_config(bus, slot, func, 0x24);
                    ahci_found = 1;
                    
                    write_serial("[PCI] Found SATA AHCI Controller!\n");
                    write_serial(" - Vendor: "); write_serial_hex(vendor);
                    write_serial(", Device: "); write_serial_hex(ahci_dev.device);
                    write_serial(", BAR5: "); write_serial_hex(ahci_dev.bar5);
                    write_serial("\n");
                    return;
                }
            }
        }
    }
    write_serial("[PCI] SATA AHCI Controller NOT found!\n");
}

typedef volatile struct {
    uint32_t clb;
    uint32_t clbu;
    uint32_t fb;
    uint32_t fbu;
    uint32_t is;
    uint32_t ie;
    uint32_t cmd;
    uint32_t rsv0;
    uint32_t tfd;
    uint32_t sig;
    uint32_t ssts;
    uint32_t sctl;
    uint32_t serr;
    uint32_t sact;
    uint32_t ci;
    uint32_t sntf;
    uint32_t fbs;
    uint32_t rsv1[11];
    uint32_t vendor[4];
} HBA_port_t;

typedef volatile struct {
    uint32_t cap;
    uint32_t ghc;
    uint32_t is;
    uint32_t pi;
    uint32_t vs;
    uint32_t ccc_ctl;
    uint32_t ccc_pts;
    uint32_t em_loc;
    uint32_t em_ctl;
    uint32_t cap2;
    uint32_t bohc;
    uint8_t  rsv[116];
    uint8_t  vendor[96];
    HBA_port_t ports[32];
} HBA_mem_t;

#define SATA_SIG_ATA    0x00000101
#define HBA_PORT_IPM_ACTIVE  1
#define HBA_PORT_DET_PRESENT 3

typedef struct {
    uint8_t  cfl:5;
    uint8_t  a:1;
    uint8_t  w:1;
    uint8_t  p:1;
    uint8_t  r:1;
    uint8_t  c:1;
    uint8_t  c_clear:1;
    uint8_t  rsv0:1;
    uint8_t  pmp:4;
    uint16_t prdtl;
    volatile uint32_t prdbc;
    uint32_t ctba;
    uint32_t ctbau;
    uint32_t rsv1[4];
} HBA_cmd_header_t;

typedef struct {
    uint32_t dba;
    uint32_t dbau;
    uint32_t rsv0;
    uint32_t dbc:22;
    uint32_t rsv1:9;
    uint32_t i:1;
} HBA_prdt_entry_t;

typedef struct {
    uint8_t  cfis[64];
    uint8_t  acmd[16];
    uint8_t  rsv[48];
    HBA_prdt_entry_t prdt_entry[1];
} HBA_cmd_table_t;

typedef struct {
    uint8_t  fis_type;
    uint8_t  pmport:4;
    uint8_t  rsv0:3;
    uint8_t  c:1;
    uint8_t  command;
    uint8_t  features;
    uint8_t  lba0;
    uint8_t  lba1;
    uint8_t  lba2;
    uint8_t  device;
    uint8_t  lba3;
    uint8_t  lba4;
    uint8_t  lba5;
    uint8_t  featuresh;
    uint8_t  countl;
    uint8_t  counth;
    uint8_t  icc;
    uint8_t  control;
    uint8_t  rsv1[4];
} FIS_REG_H2D_t;

static HBA_mem_t* hba = NULL;

void stop_port(HBA_port_t* port) {
    port->cmd &= ~0x0001;
    port->cmd &= ~0x0010;
    while (1) {
        if (port->cmd & 0x8000) continue;
        if (port->cmd & 0x4000) continue;
        break;
    }
}

void start_port(HBA_port_t* port) {
    while (port->cmd & 0x8000);
    port->cmd |= 0x0010;
    port->cmd |= 0x0001;
}

void ahci_init() {
    pci_scan();
    if (!ahci_found) {
        write_serial("[AHCI] Initialization aborted: PCI scan failed.\n");
        return;
    }
    
    uint64_t bar5_phys = ahci_dev.bar5 & ~0xFULL;
    hba = (HBA_mem_t*)(bar5_phys + HHDM_OFFSET);
    
    write_serial("[AHCI] Paging map successful. HBA: ");
    write_serial_hex((uint64_t)hba);
    write_serial("\n");
    
    hba->ghc |= 0x80000000;
    
    HBA_port_t* port = &hba->ports[0];
    uint32_t ssts = port->ssts;
    uint8_t det = ssts & 0x0F;
    uint8_t ipm = (ssts >> 8) & 0x0F;
    
    if (det != HBA_PORT_DET_PRESENT || ipm != HBA_PORT_IPM_ACTIVE) {
        write_serial("[AHCI] Port 0 has no active device. SSTS: ");
        write_serial_hex(ssts);
        write_serial("\n");
        return;
    }
    
    if (port->sig != SATA_SIG_ATA) {
        write_serial("[AHCI] Port 0 device signature mismatch. SIG: ");
        write_serial_hex(port->sig);
        write_serial("\n");
        return;
    }
    
    write_serial("[AHCI] Active SATA Drive detected. Initializing buffers...\n");
    
    stop_port(port);
    
    void* cl_phys = pmm_alloc_page();
    void* cl_page = (void*)((uint64_t)cl_phys + HHDM_OFFSET);
    port->clb = (uint32_t)(uint64_t)cl_phys;
    port->clbu = (uint32_t)((uint64_t)cl_phys >> 32);
    
    void* fis_phys = pmm_alloc_page();
    void* fis_page = (void*)((uint64_t)fis_phys + HHDM_OFFSET);
    port->fb = (uint32_t)(uint64_t)fis_phys;
    port->fbu = (uint32_t)((uint64_t)fis_phys >> 32);
    
    uint8_t* cl_bytes = (uint8_t*)cl_page;
    for (int i = 0; i < 4096; i++) cl_bytes[i] = 0;
    
    uint8_t* fis_bytes = (uint8_t*)fis_page;
    for (int i = 0; i < 4096; i++) fis_bytes[i] = 0;
    
    HBA_cmd_header_t* cmd_hdr = (HBA_cmd_header_t*)cl_page;
    void* ct_phys = pmm_alloc_page();
    void* ct_page = (void*)((uint64_t)ct_phys + HHDM_OFFSET);
    
    uint8_t* ct_bytes = (uint8_t*)ct_page;
    for (int i = 0; i < 4096; i++) ct_bytes[i] = 0;
    
    cmd_hdr[0].ctba = (uint32_t)(uint64_t)ct_phys;
    cmd_hdr[0].ctbau = (uint32_t)((uint64_t)ct_phys >> 32);
    cmd_hdr[0].prdtl = 1;
    
    start_port(port);
    write_serial("[AHCI] Port 0 initialized.\n");
}

int ahci_read(uint64_t lba, uint32_t count, uint16_t* buf) {
    if (hba == NULL) return 0;
    HBA_port_t* port = &hba->ports[0];
    
    port->is = (uint32_t)-1;
    int spin = 0;
    int slot = 0;
    
    uint64_t cl_phys = ((uint64_t)port->clbu << 32) | port->clb;
    HBA_cmd_header_t* cl = (HBA_cmd_header_t*)(cl_phys + HHDM_OFFSET);
    HBA_cmd_header_t* cmd_hdr = &cl[slot];
    
    cmd_hdr->cfl = sizeof(FIS_REG_H2D_t) / sizeof(uint32_t);
    cmd_hdr->w = 0;
    cmd_hdr->prdtl = 1;
    
    uint64_t ctba = ((uint64_t)cmd_hdr->ctbau << 32) | cmd_hdr->ctba;
    HBA_cmd_table_t* cmd_tbl = (HBA_cmd_table_t*)(ctba + HHDM_OFFSET);
    uint64_t buf_phys = (uint64_t)buf - HHDM_OFFSET;
    cmd_tbl->prdt_entry[0].dba = (uint32_t)buf_phys;
    cmd_tbl->prdt_entry[0].dbau = (uint32_t)(buf_phys >> 32);
    cmd_tbl->prdt_entry[0].dbc = (count * 512) - 1;
    cmd_tbl->prdt_entry[0].i = 1;
    
    FIS_REG_H2D_t* fis = (FIS_REG_H2D_t*)(cmd_tbl->cfis);
    uint8_t* fis_bytes = (uint8_t*)fis;
    for (size_t i = 0; i < sizeof(FIS_REG_H2D_t); i++) fis_bytes[i] = 0;
    
    fis->fis_type = 0x27;
    fis->c = 1;
    fis->command = 0x25;
    
    fis->lba0 = (uint8_t)lba;
    fis->lba1 = (uint8_t)(lba >> 8);
    fis->lba2 = (uint8_t)(lba >> 16);
    fis->device = 0x40;
    
    fis->lba3 = (uint8_t)(lba >> 24);
    fis->lba4 = (uint8_t)(lba >> 32);
    fis->lba5 = (uint8_t)(lba >> 40);
    
    fis->countl = (uint8_t)count;
    fis->counth = (uint8_t)(count >> 8);
    
    while ((port->tfd & (0x80 | 0x08)) && spin < 1000000) {
        spin++;
    }
    if (spin == 1000000) {
        write_serial("[AHCI] Port hung!\n");
        return 0;
    }
    
    port->ci = (1 << slot);
    
    while (1) {
        if ((port->ci & (1 << slot)) == 0) break;
        if (port->is & (1 << 30)) {
            write_serial("[AHCI] Disk read error!\n");
            return 0;
        }
    }
    
    if (port->is & (1 << 30)) {
        write_serial("[AHCI] Disk read error (post)!\n");
        return 0;
    }
    return 1;
}

// --- GPT & FAT32 File System ---

typedef struct {
    uint8_t  signature[8];
    uint32_t revision;
    uint32_t header_size;
    uint32_t header_crc32;
    uint32_t reserved;
    uint64_t my_lba;
    uint64_t alternate_lba;
    uint64_t first_usable_lba;
    uint64_t last_usable_lba;
    uint8_t  disk_guid[16];
    uint64_t partition_entry_lba;
    uint32_t num_partition_entries;
    uint32_t partition_entry_size;
    uint32_t partition_entries_crc32;
} __attribute__((packed)) gpt_header_t;

typedef struct {
    uint8_t  type_guid[16];
    uint8_t  unique_guid[16];
    uint64_t starting_lba;
    uint64_t ending_lba;
    uint64_t attributes;
    uint16_t name[36];
} __attribute__((packed)) gpt_entry_t;

typedef struct {
    uint8_t  jmp[3];
    uint8_t  oem[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  num_fats;
    uint16_t root_entry_count;
    uint16_t total_sectors_16;
    uint8_t  media;
    uint16_t fat_size_16;
    uint16_t sectors_per_track;
    uint16_t num_heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors_32;
    uint32_t fat_size_32;
    uint16_t ext_flags;
    uint16_t fs_version;
    uint32_t root_cluster;
    uint16_t fs_info;
    uint16_t backup_boot_sector;
    uint8_t  reserved2[12];
    uint8_t  drive_number;
    uint8_t  reserved3;
    uint8_t  boot_sig;
    uint32_t volume_serial;
    uint8_t  volume_label[11];
    uint8_t  fs_type[8];
} __attribute__((packed)) fat32_bpb_t;

typedef struct {
    uint8_t  name[8];
    uint8_t  ext[3];
    uint8_t  attr;
    uint8_t  nt_reserved;
    uint8_t  crt_time_tenth;
    uint16_t crt_time;
    uint16_t crt_date;
    uint16_t lst_acc_date;
    uint16_t fst_clus_hi;
    uint16_t wrt_time;
    uint16_t wrt_date;
    uint16_t fst_clus_lo;
    uint32_t file_size;
} __attribute__((packed)) fat32_dirent_t;

static uint64_t fat32_part_lba = 0;
static uint32_t fat32_spc = 0;          // sectors per cluster
static uint32_t fat32_cluster_bytes = 0; // bytes per cluster
static uint32_t fat32_fat_lba = 0;       // LBA of FAT1
static uint32_t fat32_data_lba = 0;      // LBA of cluster 2
static uint32_t fat32_root_cluster = 0;
static int fat32_ready = 0;

static uint64_t cluster_to_lba(uint32_t cluster) {
    return fat32_data_lba + (uint64_t)(cluster - 2) * fat32_spc;
}

static uint32_t fat32_next_cluster(uint32_t cluster) {
    uint32_t fat_offset = cluster * 4;
    uint32_t fat_sector = fat32_fat_lba + (fat_offset / 512);
    uint32_t entry_index = (fat_offset % 512) / 4;

    void* p = pmm_alloc_page();
    uint32_t* buf = (uint32_t*)((uint64_t)p + HHDM_OFFSET);
    ahci_read(fat_sector, 1, (uint16_t*)buf);
    uint32_t val = buf[entry_index] & 0x0FFFFFFF;
    pmm_free_page(p);
    return val;
}

static int fat32_read_cluster(uint32_t cluster, void* buf) {
    return ahci_read(cluster_to_lba(cluster), fat32_spc, (uint16_t*)buf);
}

int fat32_init() {
    // --- 1. GPT Header (LBA 1) ---
    void* p1 = pmm_alloc_page();
    uint8_t* gbuf = (uint8_t*)((uint64_t)p1 + HHDM_OFFSET);

    if (!ahci_read(1, 1, (uint16_t*)gbuf)) {
        write_serial("[FS] GPT read failed\n");
        pmm_free_page(p1);
        return 0;
    }

    gpt_header_t* gpt = (gpt_header_t*)gbuf;
    if (gpt->signature[0] != 'E' || gpt->signature[1] != 'F' ||
        gpt->signature[2] != 'I' || gpt->signature[3] != ' ' ||
        gpt->signature[4] != 'P' || gpt->signature[5] != 'A' ||
        gpt->signature[6] != 'R' || gpt->signature[7] != 'T') {
        write_serial("[FS] Bad GPT signature\n");
        pmm_free_page(p1);
        return 0;
    }

    uint64_t pe_lba = gpt->partition_entry_lba;
    write_serial("[FS] GPT valid. PE LBA=");
    write_serial_hex(pe_lba);
    write_serial("\n");
    pmm_free_page(p1);

    // --- 2. Partition Entries ---
    void* p2 = pmm_alloc_page();
    uint8_t* pebuf = (uint8_t*)((uint64_t)p2 + HHDM_OFFSET);

    if (!ahci_read(pe_lba, 1, (uint16_t*)pebuf)) {
        write_serial("[FS] PE read failed\n");
        pmm_free_page(p2);
        return 0;
    }

    const uint8_t esp_guid[16] = {
        0x28,0x73,0x2a,0xc1, 0x1f,0xf8, 0xd2,0x11,
        0xba,0x4b, 0x00,0xa0,0xc9,0x3e,0xc9,0x3b
    };

    int found = 0;
    for (int i = 0; i < 4; i++) {
        gpt_entry_t* e = (gpt_entry_t*)(pebuf + i * 128);
        int match = 1;
        for (int j = 0; j < 16; j++) {
            if (e->type_guid[j] != esp_guid[j]) { match = 0; break; }
        }
        if (match) {
            fat32_part_lba = e->starting_lba;
            write_serial("[FS] ESP found LBA ");
            write_serial_hex(fat32_part_lba);
            write_serial(" - ");
            write_serial_hex(e->ending_lba);
            write_serial("\n");
            found = 1;
            break;
        }
    }
    pmm_free_page(p2);
    if (!found) { write_serial("[FS] ESP not found\n"); return 0; }

    // --- 3. FAT32 BPB ---
    void* p3 = pmm_alloc_page();
    uint8_t* bbuf = (uint8_t*)((uint64_t)p3 + HHDM_OFFSET);

    if (!ahci_read(fat32_part_lba, 1, (uint16_t*)bbuf)) {
        write_serial("[FS] BPB read failed\n");
        pmm_free_page(p3);
        return 0;
    }

    fat32_bpb_t* bpb = (fat32_bpb_t*)bbuf;
    fat32_spc = bpb->sectors_per_cluster;
    fat32_cluster_bytes = fat32_spc * bpb->bytes_per_sector;
    fat32_root_cluster = bpb->root_cluster;
    fat32_fat_lba = fat32_part_lba + bpb->reserved_sectors;
    fat32_data_lba = fat32_part_lba + bpb->reserved_sectors +
                     (uint32_t)bpb->num_fats * bpb->fat_size_32;

    write_serial("[FS] BPB: spc=");   write_serial_hex(fat32_spc);
    write_serial(" clusB=");          write_serial_hex(fat32_cluster_bytes);
    write_serial(" root=");           write_serial_hex(fat32_root_cluster);
    write_serial(" fatLBA=");         write_serial_hex(fat32_fat_lba);
    write_serial(" dataLBA=");        write_serial_hex(fat32_data_lba);
    write_serial("\n");

    pmm_free_page(p3);
    fat32_ready = 1;
    return 1;
}

static int fat32_name_cmp(fat32_dirent_t* d, const char* name, const char* ext) {
    int ne = 0;
    for (int i = 0; i < 8; i++) {
        char a = d->name[i];
        char b;
        if (!ne && name[i] != '\0') { b = name[i]; } else { ne = 1; b = ' '; }
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (a != b) return 0;
    }
    int ee = 0;
    for (int i = 0; i < 3; i++) {
        char a = d->ext[i];
        char b;
        if (!ee && ext[i] != '\0') { b = ext[i]; } else { ee = 1; b = ' '; }
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (a != b) return 0;
    }
    return 1;
}

int fat32_find_file(const char* name, const char* ext,
                    uint32_t* out_cluster, uint32_t* out_size) {
    if (!fat32_ready) return 0;

    uint32_t cluster = fat32_root_cluster;
    void* p = pmm_alloc_page();
    uint8_t* buf = (uint8_t*)((uint64_t)p + HHDM_OFFSET);

    while (cluster < 0x0FFFFFF8) {
        if (!fat32_read_cluster(cluster, buf)) { pmm_free_page(p); return 0; }

        int epc = (int)(fat32_cluster_bytes / 32);
        fat32_dirent_t* dir = (fat32_dirent_t*)buf;

        for (int i = 0; i < epc; i++) {
            if (dir[i].name[0] == 0x00) { pmm_free_page(p); return 0; }
            if (dir[i].name[0] == 0xE5) continue;
            if (dir[i].attr == 0x0F)     continue;

            if (fat32_name_cmp(&dir[i], name, ext)) {
                *out_cluster = ((uint32_t)dir[i].fst_clus_hi << 16) | dir[i].fst_clus_lo;
                *out_size = dir[i].file_size;
                write_serial("[FS] Found: cluster=");
                write_serial_hex(*out_cluster);
                write_serial(" size=");
                write_serial_hex(*out_size);
                write_serial("\n");
                pmm_free_page(p);
                return 1;
            }
        }
        cluster = fat32_next_cluster(cluster);
    }
    pmm_free_page(p);
    return 0;
}

uint32_t fat32_read_file(uint32_t start_cluster, uint32_t file_size, uint8_t* out) {
    if (!fat32_ready) return 0;

    uint32_t cluster = start_cluster;
    uint32_t done = 0;

    void* tp = pmm_alloc_page();
    uint8_t* tmp = (uint8_t*)((uint64_t)tp + HHDM_OFFSET);

    while (cluster < 0x0FFFFFF8 && done < file_size) {
        if (!fat32_read_cluster(cluster, tmp)) {
            write_serial("[FS] Cluster read fail\n");
            pmm_free_page(tp);
            return 0;
        }

        uint32_t to_copy = fat32_cluster_bytes;
        if (done + to_copy > file_size) to_copy = file_size - done;

        memcpy(out + done, tmp, to_copy);

        done += to_copy;
        cluster = fat32_next_cluster(cluster);
    }

    pmm_free_page(tp);
    return done;
}

void fat32_list_root() {
    if (!fat32_ready) return;

    uint32_t cluster = fat32_root_cluster;
    void* p = pmm_alloc_page();
    uint8_t* buf = (uint8_t*)((uint64_t)p + HHDM_OFFSET);

    write_serial("[FS] Root directory:\n");

    while (cluster < 0x0FFFFFF8) {
        if (!fat32_read_cluster(cluster, buf)) break;

        int epc = (int)(fat32_cluster_bytes / 32);
        fat32_dirent_t* dir = (fat32_dirent_t*)buf;

        for (int i = 0; i < epc; i++) {
            if (dir[i].name[0] == 0x00) goto list_done;
            if (dir[i].name[0] == 0xE5) continue;
            if (dir[i].attr == 0x0F) continue;

            write_serial("  ");
            for (int j = 0; j < 8; j++) {
                char c = dir[i].name[j];
                if (c == ' ') break;
                write_serial_char(c);
            }
            if (dir[i].ext[0] != ' ') {
                write_serial(".");
                for (int j = 0; j < 3; j++) {
                    char c = dir[i].ext[j];
                    if (c == ' ') break;
                    write_serial_char(c);
                }
            }
            if (dir[i].attr & 0x10) {
                write_serial(" <DIR>");
            } else {
                write_serial(" size=");
                write_serial_hex(dir[i].file_size);
            }
            write_serial("\n");
        }
        cluster = fat32_next_cluster(cluster);
    }
list_done:
    pmm_free_page(p);
}

// --- GDT (Global Descriptor Table) ---
struct gdt_entry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_middle;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
} __attribute__((packed));

struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

struct tss_descriptor {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_middle;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
    uint32_t base_upper32;
    uint32_t reserved;
} __attribute__((packed));

struct tss_entry {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

static struct gdt_entry gdt[7];
static struct gdt_ptr gp;
static struct tss_entry tss;
static uint8_t tss_kernel_stack[16384];

void gdt_set_gate(int num, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    gdt[num].base_low = (base & 0xFFFF);
    gdt[num].base_middle = (base >> 16) & 0xFF;
    gdt[num].base_high = (base >> 24) & 0xFF;
    gdt[num].limit_low = (limit & 0xFFFF);
    gdt[num].granularity = ((limit >> 16) & 0x0F) | (gran & 0xF0);
    gdt[num].access = access;
}

void gdt_init() {
    gp.limit = (sizeof(struct gdt_entry) * 7) - 1;
    gp.base = (uint64_t)&gdt;
    
    gdt_set_gate(0, 0, 0, 0, 0);                // Null
    gdt_set_gate(1, 0, 0xFFFFFFFF, 0x9A, 0xAF); // Kernel Code
    gdt_set_gate(2, 0, 0xFFFFFFFF, 0x92, 0xCF); // Kernel Data
    gdt_set_gate(3, 0, 0xFFFFFFFF, 0xF2, 0xCF); // User Data
    gdt_set_gate(4, 0, 0xFFFFFFFF, 0xFA, 0xAF); // User Code
    
    // Initialize TSS
    uint8_t* tss_ptr = (uint8_t*)&tss;
    for (size_t i = 0; i < sizeof(struct tss_entry); i++) {
        tss_ptr[i] = 0;
    }
    
    tss.rsp0 = (uint64_t)&tss_kernel_stack[16384];
    tss.iomap_base = sizeof(struct tss_entry);
    
    uint64_t tss_base = (uint64_t)&tss;
    uint32_t tss_limit = sizeof(struct tss_entry) - 1;
    
    struct tss_descriptor* desc = (struct tss_descriptor*)&gdt[5];
    desc->limit_low = (tss_limit & 0xFFFF);
    desc->base_low = (tss_base & 0xFFFF);
    desc->base_middle = (tss_base >> 16) & 0xFF;
    desc->access = 0x89; // Present, Ring 0, Type 9 (64-bit TSS)
    desc->granularity = ((tss_limit >> 16) & 0x0F);
    desc->base_high = (tss_base >> 24) & 0xFF;
    desc->base_upper32 = (tss_base >> 32) & 0xFFFFFFFF;
    desc->reserved = 0;
    
    __asm__ volatile(
        "lgdt (%0)\n\t"
        "push $0x08\n\t"
        "lea 1f(%%rip), %%rax\n\t"
        "push %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        "mov $0x10, %%ax\n\t"
        "mov %%ax, %%ds\n\t"
        "mov %%ax, %%es\n\t"
        "mov %%ax, %%fs\n\t"
        "mov %%ax, %%gs\n\t"
        "mov %%ax, %%ss\n\t"
        :
        : "r"(&gp)
        : "rax", "memory"
    );
    
    // Load Task Register (0x28 is selector for GDT entry 5)
    __asm__ volatile("ltr %%ax" : : "a"((uint16_t)0x28));
    
    write_serial("[GDT Dump]\n");
    uint64_t* gdt_raw = (uint64_t*)&gdt;
    for (int i = 0; i < 7; i++) {
        write_serial(" GDT["); write_serial_hex(i); write_serial("]: ");
        write_serial_hex(gdt_raw[i]);
        write_serial("\n");
    }
    
    write_serial("[GDT] Segment selectors and TSS reloaded successfully.\n");
}

// --- IDT (Interrupt Descriptor Table) & PIC ---
struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  attributes;
    uint16_t offset_middle;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

struct idt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct idt_entry idt[256];
static struct idt_ptr ip;

struct regs {
    uint64_t rax, rbx, rcx, rdx, rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t int_no, err_code;
    uint64_t rip, cs, rflags, rsp, ss;
};

void idt_set_gate(uint8_t num, uint64_t base, uint16_t sel, uint8_t flags) {
    idt[num].offset_low = (base & 0xFFFF);
    idt[num].offset_middle = (base >> 16) & 0xFFFF;
    idt[num].offset_high = (base >> 32) & 0xFFFFFFFF;
    idt[num].selector = sel;
    idt[num].ist = 0;
    idt[num].attributes = flags;
    idt[num].reserved = 0;
}

// --- VFS File Structure ---
#define MAX_FD 16

typedef struct {
    uint32_t start_cluster;
    uint32_t size;
    uint32_t offset;
    int is_open;
} file_t;

// --- ELF64 Structures ---
#define EI_NIDENT 16
#define PT_LOAD 1

typedef struct {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} Elf64_Phdr;

// --- Process Control Block (PCB) & Scheduler ---
#define KERNEL_STACK_SIZE 16384 // 16 KB

typedef enum { TASK_READY, TASK_RUNNING, TASK_BLOCKED } task_state_t;

typedef struct process {
    int id;
    task_state_t state;
    uint64_t rsp;               // saved stack pointer (points to struct regs on stack)
    uint64_t cr3;               // page table root physical address
    void* kernel_stack;         // base pointer of allocated kernel stack
    file_t fds[MAX_FD];
    struct process* next;
} process_t;

volatile uint64_t kernel_syscall_stack_top = 0;

static process_t* ready_queue = NULL;
static process_t* current_process = NULL;
static int next_pid = 1;

void add_to_queue(process_t* proc) {
    if (ready_queue == NULL) {
        ready_queue = proc;
    } else {
        process_t* curr = ready_queue;
        while (curr->next != NULL) {
            curr = curr->next;
        }
        curr->next = proc;
    }
}

uint64_t schedule(uint64_t current_rsp) {
    write_serial("[Sched] schedule() called. Current PID: ");
    if (current_process) {
        write_serial_hex(current_process->id);
    } else {
        write_serial("NULL");
    }
    write_serial(", Ready Queue: ");
    if (ready_queue) {
        write_serial_hex(ready_queue->id);
        if (ready_queue->next) {
            write_serial(" -> ");
            write_serial_hex(ready_queue->next->id);
        }
    } else {
        write_serial("NULL");
    }
    write_serial("\n");

    if (ready_queue == NULL) {
        if (current_process != NULL && current_process->state != TASK_RUNNING && current_process->state != TASK_READY) {
            write_serial("[Sched] All tasks finished. Halting CPU.\n");
            printk("\n[Kernel] All processes exited. Halting CPU.\n");
            for (;;) {
                __asm__ volatile("hlt");
            }
        }
        return current_rsp;
    }
    
    if (current_process != NULL) {
        if (current_process->state == TASK_RUNNING || current_process->state == TASK_READY) {
            current_process->rsp = current_rsp;
            current_process->state = TASK_READY;
            add_to_queue(current_process);
        } else {
            write_serial(" - Process PID ");
            write_serial_hex(current_process->id);
            write_serial(" exited/blocked, not adding back.\n");
        }
    }
    
    process_t* next = ready_queue;
    ready_queue = ready_queue->next;
    next->next = NULL;
    
    next->state = TASK_RUNNING;
    current_process = next;
    
    tss.rsp0 = (uint64_t)next->kernel_stack + KERNEL_STACK_SIZE;
    kernel_syscall_stack_top = tss.rsp0;
    
    __asm__ volatile("mov %0, %%cr3" : : "r"(next->cr3));
    
    return next->rsp;
}

uint64_t create_process_pml4() {
    void* page = pmm_alloc_page();
    if (!page) return 0;
    
    uint64_t* new_pml4 = (uint64_t*)((uint64_t)page + HHDM_OFFSET);
    
    // Clear user space entries (0 - 255)
    memset(new_pml4, 0, 256 * sizeof(uint64_t));
    
    // Copy kernel space entries (256 - 511) from kernel_pml4
    memcpy(&new_pml4[256], &kernel_pml4[256], 256 * sizeof(uint64_t));
    
    return (uint64_t)page; // Return physical address
}

process_t* create_user_process(void (*entry_point)(), uint64_t user_stack_virt) {
    process_t* proc = (process_t*)kmalloc(sizeof(process_t));
    proc->id = next_pid++;
    proc->state = TASK_READY;
    proc->next = NULL;
    
    proc->kernel_stack = kmalloc(KERNEL_STACK_SIZE);
    proc->cr3 = create_process_pml4();
    
    for (int i = 0; i < MAX_FD; i++) {
        proc->fds[i].is_open = 0;
        proc->fds[i].offset = 0;
        proc->fds[i].size = 0;
        proc->fds[i].start_cluster = 0;
    }
    
    uint8_t* kstack_top = (uint8_t*)proc->kernel_stack + KERNEL_STACK_SIZE;
    struct regs* r = (struct regs*)(kstack_top - sizeof(struct regs));
    
    memset(r, 0, sizeof(struct regs));
    
    r->ss = 0x1B;                              // User Data
    r->rsp = user_stack_virt;                  // User stack
    r->rflags = 0x202;                         // IF = 1
    r->cs = 0x23;                              // User Code
    r->rip = (uint64_t)entry_point;
    
    proc->rsp = (uint64_t)r;
    
    return proc;
}

process_t* spawn_elf_process(const char* name, const char* ext) {
    uint32_t cluster = 0;
    uint32_t size = 0;
    
    // Find ELF file on FAT32
    if (!fat32_find_file(name, ext, &cluster, &size)) {
        write_serial("[ELF] Failed to find ELF file\n");
        return NULL;
    }
    
    // Allocate buffer for ELF contents
    uint8_t* elf_buf = (uint8_t*)kmalloc(size);
    if (!elf_buf) {
        write_serial("[ELF] Failed to allocate buffer for ELF file\n");
        return NULL;
    }
    
    // Read file from disk
    uint32_t bytes_read = fat32_read_file(cluster, size, elf_buf);
    if (bytes_read != size) {
        write_serial("[ELF] Failed to read ELF file completely\n");
        kfree(elf_buf);
        return NULL;
    }
    
    // Validate ELF Header
    Elf64_Ehdr* ehdr = (Elf64_Ehdr*)elf_buf;
    if (ehdr->e_ident[0] != 0x7F || ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L' || ehdr->e_ident[3] != 'F') {
        write_serial("[ELF] Invalid ELF Magic\n");
        kfree(elf_buf);
        return NULL;
    }
    if (ehdr->e_ident[4] != 2) { // ELFCLASS64
        write_serial("[ELF] Not 64-bit ELF\n");
        kfree(elf_buf);
        return NULL;
    }
    if (ehdr->e_machine != 62) { // EM_X86_64
        write_serial("[ELF] Not x86_64 ELF\n");
        kfree(elf_buf);
        return NULL;
    }
    
    // Create new process PML4 page tables
    uint64_t pml4_phys = create_process_pml4();
    if (!pml4_phys) {
        write_serial("[ELF] Failed to create process PML4\n");
        kfree(elf_buf);
        return NULL;
    }
    uint64_t* pml4 = (uint64_t*)(pml4_phys + HHDM_OFFSET);
    
    // Loop program headers to map PT_LOAD segments
    Elf64_Phdr* phdr = (Elf64_Phdr*)(elf_buf + ehdr->e_phoff);
    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type == PT_LOAD) {
            uint64_t p_vaddr = phdr[i].p_vaddr;
            uint64_t p_offset = phdr[i].p_offset;
            uint64_t p_filesz = phdr[i].p_filesz;
            uint64_t p_memsz = phdr[i].p_memsz;
            
            uint64_t start_vaddr = p_vaddr & ~0xFFFULL;
            uint64_t end_vaddr = (p_vaddr + p_memsz + 4095) & ~0xFFFULL;
            
            for (uint64_t v = start_vaddr; v < end_vaddr; v += 4096) {
                void* phys = pmm_alloc_page();
                vmm_map_page(pml4, v, (uint64_t)phys, PTE_PRESENT | PTE_WRITE | PTE_USER);
                
                // Zero the page
                uint8_t* dest_page = (uint8_t*)((uint64_t)phys + HHDM_OFFSET);
                memset(dest_page, 0, 4096);
                
                // Copy segment file data into this page
                uint64_t file_start = p_vaddr;
                uint64_t file_end = p_vaddr + p_filesz;
                
                uint64_t overlap_start = (v > file_start) ? v : file_start;
                uint64_t overlap_end = ((v + 4096) < file_end) ? (v + 4096) : file_end;
                
                if (overlap_start < overlap_end) {
                    uint64_t dest_offset = overlap_start - v;
                    uint64_t src_offset = p_offset + (overlap_start - file_start);
                    uint64_t copy_size = overlap_end - overlap_start;
                    
                    uint8_t* src = (uint8_t*)elf_buf + src_offset;
                    uint8_t* dest = dest_page + dest_offset;
                    memcpy(dest, src, copy_size);
                }
            }
        }
    }
    
    // Allocate stack page at 0x700000
    uint64_t user_stack_virt = 0x700000;
    void* stack_phys = pmm_alloc_page();
    vmm_map_page(pml4, user_stack_virt, (uint64_t)stack_phys, PTE_PRESENT | PTE_WRITE | PTE_USER);
    // Clear stack page
    uint8_t* stack_page = (uint8_t*)((uint64_t)stack_phys + HHDM_OFFSET);
    memset(stack_page, 0, 4096);
    
    // Create process control block (PCB)
    process_t* proc = (process_t*)kmalloc(sizeof(process_t));
    proc->id = next_pid++;
    proc->state = TASK_READY;
    proc->next = NULL;
    proc->cr3 = pml4_phys;
    
    // Initialize file descriptors
    for (int i = 0; i < MAX_FD; i++) {
        proc->fds[i].is_open = 0;
        proc->fds[i].offset = 0;
        proc->fds[i].size = 0;
        proc->fds[i].start_cluster = 0;
    }
    
    // Allocate kernel stack
    proc->kernel_stack = kmalloc(KERNEL_STACK_SIZE);
    uint8_t* kstack_top = (uint8_t*)proc->kernel_stack + KERNEL_STACK_SIZE;
    struct regs* r = (struct regs*)(kstack_top - sizeof(struct regs));
    
    memset(r, 0, sizeof(struct regs));
    
    r->ss = 0x1B;                              // User Data Selector
    r->rsp = user_stack_virt + 4088;           // User stack top
    r->rflags = 0x202;                         // IF = 1
    r->cs = 0x23;                              // User Code Selector
    r->rip = ehdr->e_entry;                    // Entry point from ELF Header
    
    proc->rsp = (uint64_t)r;
    
    kfree(elf_buf);
    write_serial("[ELF] Successfully loaded ");
    write_serial(name);
    write_serial(".");
    write_serial(ext);
    write_serial(" at entry point ");
    write_serial_hex(ehdr->e_entry);
    write_serial("\n");
    
    return proc;
}

// --- Classic 16x16 Cursor Arrow Shape (0=transparent, 1=white, 2=black border) ---
static const uint8_t cursor_arrow[16][16] = {
    {2,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {2,1,2,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {2,1,1,2,0,0,0,0,0,0,0,0,0,0,0,0},
    {2,1,1,1,2,0,0,0,0,0,0,0,0,0,0,0},
    {2,1,1,1,1,2,0,0,0,0,0,0,0,0,0,0},
    {2,1,1,1,1,1,2,0,0,0,0,0,0,0,0,0},
    {2,1,1,1,1,1,1,2,0,0,0,0,0,0,0,0},
    {2,1,1,1,1,1,1,1,2,0,0,0,0,0,0,0},
    {2,1,1,1,1,1,1,1,1,2,0,0,0,0,0,0},
    {2,1,1,1,1,1,2,2,2,2,2,0,0,0,0,0},
    {2,1,1,2,1,1,2,0,0,0,0,0,0,0,0,0},
    {2,1,2,0,2,1,1,2,0,0,0,0,0,0,0,0},
    {2,2,0,0,2,1,1,2,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,2,1,1,2,0,0,0,0,0,0,0},
    {0,0,0,0,0,2,1,1,2,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,2,2,2,0,0,0,0,0,0,0}
};

static int prev_mouse_x = 100;
static int prev_mouse_y = 100;
static uint32_t cursor_backup[16*16];
static int cursor_backed_up = 0;

void backup_cursor(int x, int y) {
    if (!fb || !backbuffer) return;
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 16; col++) {
            int px = x + col;
            int py = y + row;
            if (px < (int)fb->width && py < (int)fb->height) {
                cursor_backup[row * 16 + col] = backbuffer[py * (fb->pitch / 4) + px];
            } else {
                cursor_backup[row * 16 + col] = 0;
            }
        }
    }
    cursor_backed_up = 1;
}

void restore_cursor(int x, int y) {
    if (!fb || !backbuffer || !cursor_backed_up) return;
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 16; col++) {
            int px = x + col;
            int py = y + row;
            if (px < (int)fb->width && py < (int)fb->height) {
                backbuffer[py * (fb->pitch / 4) + px] = cursor_backup[row * 16 + col];
            }
        }
    }
    cursor_backed_up = 0;
}

void draw_cursor(int x, int y) {
    if (!fb || !backbuffer) return;
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 16; col++) {
            int px = x + col;
            int py = y + row;
            if (px < (int)fb->width && py < (int)fb->height) {
                uint8_t color_type = cursor_arrow[row][col];
                if (color_type == 1) {
                    backbuffer[py * (fb->pitch / 4) + px] = 0xFFFFFF;
                } else if (color_type == 2) {
                    backbuffer[py * (fb->pitch / 4) + px] = 0x000000;
                }
            }
        }
    }
}

void blit_rect(int x, int y, int w, int h) {
    if (!fb || !backbuffer) return;
    uint32_t* phys_lfb = (uint32_t*)fb->address;
    uint32_t pitch_pixels = fb->pitch / 4;
    for (int row = 0; row < h; row++) {
        int py = y + row;
        if (py >= (int)fb->height) break;
        int px = x;
        int copy_pixels = w;
        if (px + copy_pixels > (int)fb->width) {
            copy_pixels = (int)fb->width - px;
        }
        if (copy_pixels > 0) {
            memcpy(&phys_lfb[py * pitch_pixels + px], &backbuffer[py * pitch_pixels + px], copy_pixels * 4);
        }
    }
}

static uint64_t timer_ticks = 0;

struct window {
    int x, y;
    int width, height;
    const char* title;
    uint32_t bg_color;
    int is_dragging;
    int drag_offset_x, drag_offset_y;
    struct window* next;
};

static struct window* window_list = NULL;
static struct window* dragged_window = NULL;

static struct window win_file_manager;
static struct window win_sys_monitor;

void draw_string(const char* str, uint32_t x, uint32_t y, uint32_t color, uint32_t scale) {
    uint32_t cur_x = x;
    while (*str) {
        draw_char(*str, cur_x, y, color, scale);
        cur_x += 8 * scale;
        str++;
    }
}

void draw_fill_rect(int start_x, int start_y, int w, int h, uint32_t color) {
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            draw_pixel(start_x + x, start_y + y, color);
        }
    }
}

void draw_rect(int start_x, int start_y, int w, int h, uint32_t color) {
    for (int x = 0; x < w; x++) {
        draw_pixel(start_x + x, start_y, color);
        draw_pixel(start_x + x, start_y + h - 1, color);
    }
    for (int y = 0; y < h; y++) {
        draw_pixel(start_x, start_y + y, color);
        draw_pixel(start_x + w - 1, start_y + y, color);
    }
}

int mystrcmp(const char* s1, const char* s2) {
    while (*s1 && (*s1 == *s2)) {
        s1++;
        s2++;
    }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

void draw_system_monitor_content(struct window* win) {
    int cx = win->x + 10;
    int cy = win->y + 35;
    
    uint64_t uptime_sec = timer_ticks / 18;
    char uptime_str[32] = "Uptime: ";
    int uptime_val = (int)uptime_sec;
    int len = 8;
    
    char num_buf[16];
    int num_idx = 0;
    if (uptime_val == 0) {
        num_buf[num_idx++] = '0';
    } else {
        while (uptime_val > 0) {
            num_buf[num_idx++] = '0' + (uptime_val % 10);
            uptime_val /= 10;
        }
    }
    for (int i = num_idx - 1; i >= 0; i--) {
        uptime_str[len++] = num_buf[i];
    }
    uptime_str[len++] = ' ';
    uptime_str[len++] = 's';
    uptime_str[len++] = '\0';
    
    draw_string(uptime_str, cx, cy, 0x000000, 1);
    
    size_t used_pages = pmm_total_pages - pmm_free_pages;
    size_t mem_percent = 0;
    if (pmm_total_pages > 0) {
        mem_percent = (used_pages * 100) / pmm_total_pages;
    }
    
    draw_string("RAM Usage:", cx, cy + 25, 0x000000, 1);
    
    int bar_w = win->width - 20;
    int bar_h = 16;
    int bar_x = cx;
    int bar_y = cy + 40;
    draw_fill_rect(bar_x, bar_y, bar_w, bar_h, 0xDDDDDD);
    
    int fill_w = (bar_w * (int)mem_percent) / 100;
    if (fill_w > bar_w) fill_w = bar_w;
    if (fill_w < 0) fill_w = 0;
    draw_fill_rect(bar_x, bar_y, fill_w, bar_h, 0x4169E1);
    draw_rect(bar_x, bar_y, bar_w, bar_h, 0x888888);
    
    size_t total_mb = pmm_total_pages / 256;
    size_t used_mb = used_pages / 256;
    
    char mem_str[48] = "";
    int m_len = 0;
    int temp_used = (int)used_mb;
    char temp_buf[16];
    int temp_idx = 0;
    if (temp_used == 0) temp_buf[temp_idx++] = '0';
    else {
        while (temp_used > 0) {
            temp_buf[temp_idx++] = '0' + (temp_used % 10);
            temp_used /= 10;
        }
    }
    for (int i = temp_idx - 1; i >= 0; i--) mem_str[m_len++] = temp_buf[i];
    
    mem_str[m_len++] = '/';
    
    int temp_total = (int)total_mb;
    temp_idx = 0;
    if (temp_total == 0) temp_buf[temp_idx++] = '0';
    else {
        while (temp_total > 0) {
            temp_buf[temp_idx++] = '0' + (temp_total % 10);
            temp_total /= 10;
        }
    }
    for (int i = temp_idx - 1; i >= 0; i--) mem_str[m_len++] = temp_buf[i];
    
    mem_str[m_len++] = ' ';
    mem_str[m_len++] = 'M';
    mem_str[m_len++] = 'B';
    mem_str[m_len++] = ' ';
    mem_str[m_len++] = '(';
    
    int temp_perc = (int)mem_percent;
    temp_idx = 0;
    if (temp_perc == 0) temp_buf[temp_idx++] = '0';
    else {
        while (temp_perc > 0) {
            temp_buf[temp_idx++] = '0' + (temp_perc % 10);
            temp_perc /= 10;
        }
    }
    for (int i = temp_idx - 1; i >= 0; i--) mem_str[m_len++] = temp_buf[i];
    
    mem_str[m_len++] = '%';
    mem_str[m_len++] = ')';
    mem_str[m_len++] = '\0';
    
    draw_string(mem_str, cx, cy + 65, 0x000000, 1);
    
    draw_string("CPU Status: Running (60 FPS)", cx, cy + 95, 0x333333, 1);
    draw_string("Tasks Active: 2 (Scheduler OK)", cx, cy + 115, 0x333333, 1);
}

void draw_file_manager_content(struct window* win) {
    int cx = win->x + 10;
    int cy = win->y + 35;
    
    draw_fill_rect(cx, cy, 14, 10, 0xD4A373);
    draw_fill_rect(cx, cy - 2, 6, 2, 0xD4A373);
    draw_string("Files on SATA BPB", cx + 22, cy, 0x000000, 1);
    
    for (int x = 0; x < win->width - 20; x++) {
        draw_pixel(cx + x, cy + 18, 0x888888);
    }
    
    int file_y = cy + 28;
    
    draw_fill_rect(cx, file_y + 1, 10, 12, 0x4682B4);
    draw_string("KERNEL.ELF", cx + 18, file_y + 3, 0x000000, 1);
    draw_string("71 KB", cx + 180, file_y + 3, 0x555555, 1);
    
    draw_fill_rect(cx, file_y + 19, 10, 12, 0x4682B4);
    draw_string("HELLO.ELF", cx + 18, file_y + 21, 0x000000, 1);
    draw_string("5 KB", cx + 180, file_y + 21, 0x555555, 1);
    
    draw_fill_rect(cx, file_y + 37, 10, 12, 0x4682B4);
    draw_string("LIMINE.CFG", cx + 18, file_y + 39, 0x000000, 1);
    draw_string("72 B", cx + 180, file_y + 39, 0x555555, 1);
    
    draw_fill_rect(cx, file_y + 55, 10, 12, 0x4682B4);
    draw_string("LIMINE.CON", cx + 18, file_y + 57, 0x000000, 1);
    draw_string("77 B", cx + 180, file_y + 57, 0x555555, 1);

    draw_fill_rect(cx, file_y + 73, 10, 12, 0x4682B4);
    draw_string("NVVARS", cx + 18, file_y + 75, 0x000000, 1);
    draw_string("1 KB", cx + 180, file_y + 75, 0x555555, 1);
    
    draw_string("AHCI SATA Partition: OK", cx, cy + 140, 0x006400, 1);
}

void draw_window(struct window* win, int is_active) {
    if (!win) return;
    draw_fill_rect(win->x, win->y, win->width, win->height, win->bg_color);
    
    uint32_t title_bar_color = is_active ? 0x2A52BE : 0x555555;
    draw_fill_rect(win->x, win->y, win->width, 22, title_bar_color);
    draw_string(win->title, win->x + 8, win->y + 5, 0xFFFFFF, 1);
    
    draw_fill_rect(win->x + win->width - 20, win->y + 3, 16, 16, 0xCC3333);
    draw_char('X', win->x + win->width - 16, win->y + 7, 0xFFFFFF, 1);
    
    draw_rect(win->x, win->y, win->width, win->height, 0x333333);
    
    if (mystrcmp(win->title, "System Monitor") == 0) {
        draw_system_monitor_content(win);
    } else if (mystrcmp(win->title, "File Manager") == 0) {
        draw_file_manager_content(win);
    }
}

void draw_dock() {
    if (!fb) return;
    int dock_w = 400;
    int dock_h = 45;
    int dock_x = (fb->width - dock_w) / 2;
    int dock_y = fb->height - dock_h - 10;
    
    draw_fill_rect(dock_x, dock_y, dock_w, dock_h, 0x1A1A1A);
    draw_rect(dock_x, dock_y, dock_w, dock_h, 0x555555);
    
    int icon_size = 28;
    int icon_y = dock_y + (dock_h - icon_size) / 2;
    
    draw_fill_rect(dock_x + 30, icon_y, icon_size, icon_size, 0x336699);
    draw_char('S', dock_x + 30 + 10, icon_y + 10, 0xFFFFFF, 1);
    
    draw_fill_rect(dock_x + 90, icon_y, icon_size, icon_size, 0x996633);
    draw_char('F', dock_x + 90 + 10, icon_y + 10, 0xFFFFFF, 1);
    
    draw_fill_rect(dock_x + 150, icon_y, icon_size, icon_size, 0x333333);
    draw_char('T', dock_x + 150 + 10, icon_y + 10, 0xFFFFFF, 1);
    
    draw_string("ProximaOS v2", dock_x + 230, dock_y + 18, 0x00FF00, 1);
}

void draw_window_recursive(struct window* win) {
    if (!win) return;
    draw_window_recursive(win->next);
    draw_window(win, (win == window_list));
}

void graphics_compose() {
    if (!fb || !backbuffer) return;
    
    uint32_t pitch_div_4 = fb->pitch / 4;
    for (uint32_t y = 0; y < fb->height; y++) {
        for (uint32_t x = 0; x < fb->width; x++) {
            uint8_t r = 0x11 + (x * 0x15) / fb->width;
            uint8_t g = 0x18 + (y * 0x10) / fb->height;
            uint8_t b = 0x33 + ((x + y) * 0x20) / (fb->width + fb->height);
            backbuffer[y * pitch_div_4 + x] = (r << 16) | (g << 8) | b;
        }
    }
    
    draw_dock();
    draw_window_recursive(window_list);
    draw_cursor(mouse_x, mouse_y);
    
    memcpy((uint32_t*)fb->address, backbuffer, fb->pitch * fb->height);
}

void graphics_update_cursor(int new_x, int new_y) {
    if (!fb || !backbuffer) return;
    restore_cursor(prev_mouse_x, prev_mouse_y);
    blit_rect(prev_mouse_x, prev_mouse_y, 16, 16);
    
    backup_cursor(new_x, new_y);
    draw_cursor(new_x, new_y);
    blit_rect(new_x, new_y, 16, 16);
    
    prev_mouse_x = new_x;
    prev_mouse_y = new_y;
}

void init_backbuffer() {
    write_serial("[GUI] init_backbuffer start. kernel_pml4="); write_serial_hex((uint64_t)kernel_pml4); write_serial("\n");
    if (!fb) {
        write_serial("[GUI] fb is NULL!\n");
        return;
    }
    write_serial("[GUI] fb width="); write_serial_hex(fb->width); write_serial("\n");
    write_serial("[GUI] fb height="); write_serial_hex(fb->height); write_serial("\n");
    write_serial("[GUI] fb pitch="); write_serial_hex(fb->pitch); write_serial("\n");
    write_serial("[GUI] fb bpp="); write_serial_hex(fb->bpp); write_serial("\n");
    
    size_t size = fb->pitch * fb->height;
    size_t num_pages = (size + 4095) / 4096;
    write_serial("[GUI] size="); write_serial_hex(size); write_serial(" pages="); write_serial_hex(num_pages); write_serial("\n");
    
    uint64_t virt_start = 0xffff900010000000ULL;
    
    write_serial("[GUI] mapping pages...\n");
    for (size_t i = 0; i < num_pages; i++) {
        void* phys = pmm_alloc_page();
        if (i == 0 || i == num_pages - 1) {
            write_serial(" i="); write_serial_hex(i);
            write_serial(" phys="); write_serial_hex((uint64_t)phys);
            write_serial("\n");
        }
        vmm_map_page(kernel_pml4, virt_start + i * 4096, (uint64_t)phys, PTE_PRESENT | PTE_WRITE);
    }
    
    write_serial("[GUI] pages mapped. reloading CR3...\n");
    // Flush TLB (reload CR3) to activate new page tables
    __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" : : : "rax", "memory");
    write_serial("[GUI] CR3 reloaded. filling backbuffer...\n");
    
    backbuffer = (uint32_t*)virt_start;
    
    // Initialize demo windows
    win_file_manager.x = 80;
    win_file_manager.y = 80;
    win_file_manager.width = 300;
    win_file_manager.height = 200;
    win_file_manager.title = "File Manager";
    win_file_manager.bg_color = 0xF0F0F0;
    win_file_manager.is_dragging = 0;
    win_file_manager.next = &win_sys_monitor;
    
    win_sys_monitor.x = 200;
    win_sys_monitor.y = 150;
    win_sys_monitor.width = 400;
    win_sys_monitor.height = 250;
    win_sys_monitor.title = "System Monitor";
    win_sys_monitor.bg_color = 0xE6E6FA;
    win_sys_monitor.is_dragging = 0;
    win_sys_monitor.next = NULL;
    
    window_list = &win_file_manager;
    
    write_serial("[GUI] composing initial screen...\n");
    graphics_compose();
    write_serial("[GUI] Double-buffering initialized.\n");
}

// --- PS/2 Mouse Driver ---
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
        case 2:
            mouse_packet[2] = data;
            mouse_cycle = 0;
            
            int x_sign = (mouse_packet[0] & 0x10) != 0;
            int y_sign = (mouse_packet[0] & 0x20) != 0;
            
            int rel_x = mouse_packet[1];
            int rel_y = mouse_packet[2];
            
            if (x_sign) rel_x -= 256;
            if (y_sign) rel_y -= 256;
            
            int new_x = mouse_x + rel_x;
            int new_y = mouse_y - rel_y;
            
            if (new_x < 0) new_x = 0;
            if (new_x >= (int)fb->width) new_x = fb->width - 1;
            if (new_y < 0) new_y = 0;
            if (new_y >= (int)fb->height) new_y = fb->height - 1;
            
            mouse_x = new_x;
            mouse_y = new_y;
            
            int left_clicked = (mouse_packet[0] & 1) != 0;
            static int prev_left_clicked = 0;
            int left_clicked_edge = left_clicked && !prev_left_clicked;
            prev_left_clicked = left_clicked;
            
            // Drag and Drop & Focus Management
            if (left_clicked) {
                if (!dragged_window) {
                    struct window* prev = NULL;
                    struct window* curr = window_list;
                    int hit_window = 0;
                    while (curr) {
                        if (mouse_x >= curr->x && mouse_x < curr->x + curr->width &&
                            mouse_y >= curr->y && mouse_y < curr->y + 22) {
                            
                            hit_window = 1;
                            // Check if L-click is on [X] close button
                            if (mouse_x >= curr->x + curr->width - 20 && mouse_x < curr->x + curr->width - 4 &&
                                mouse_y >= curr->y + 3 && mouse_y < curr->y + 19) {
                                if (prev) {
                                    prev->next = curr->next;
                                } else {
                                    window_list = curr->next;
                                }
                                break;
                            }
                            
                            // Bring to front
                            if (prev) {
                                prev->next = curr->next;
                                curr->next = window_list;
                                window_list = curr;
                            }
                            
                            dragged_window = curr;
                            curr->is_dragging = 1;
                            curr->drag_offset_x = mouse_x - curr->x;
                            curr->drag_offset_y = mouse_y - curr->y;
                            break;
                        }
                        prev = curr;
                        curr = curr->next;
                    }
                    
                    if (!hit_window && left_clicked_edge && fb) {
                        int dock_w = 400;
                        int dock_h = 45;
                        int dock_x = (fb->width - dock_w) / 2;
                        int dock_y = fb->height - dock_h - 10;
                        int icon_y_start = dock_y + 8;
                        int icon_y_end = dock_y + 36;
                        
                        if (mouse_y >= icon_y_start && mouse_y <= icon_y_end) {
                            // System Monitor Icon (S)
                            if (mouse_x >= dock_x + 30 && mouse_x <= dock_x + 58) {
                                int in_list = 0;
                                struct window* c = window_list;
                                while (c) {
                                    if (c == &win_sys_monitor) { in_list = 1; break; }
                                    c = c->next;
                                }
                                if (!in_list) {
                                    win_sys_monitor.next = window_list;
                                    window_list = &win_sys_monitor;
                                } else {
                                    struct window* p_prev = NULL;
                                    struct window* p_curr = window_list;
                                    while (p_curr) {
                                        if (p_curr == &win_sys_monitor) {
                                            if (p_prev) {
                                                p_prev->next = p_curr->next;
                                                p_curr->next = window_list;
                                                window_list = p_curr;
                                            }
                                            break;
                                        }
                                        p_prev = p_curr;
                                        p_curr = p_curr->next;
                                    }
                                }
                            }
                            // File Manager Icon (F)
                            else if (mouse_x >= dock_x + 90 && mouse_x <= dock_x + 118) {
                                int in_list = 0;
                                struct window* c = window_list;
                                while (c) {
                                    if (c == &win_file_manager) { in_list = 1; break; }
                                    c = c->next;
                                }
                                if (!in_list) {
                                    win_file_manager.next = window_list;
                                    window_list = &win_file_manager;
                                } else {
                                    struct window* p_prev = NULL;
                                    struct window* p_curr = window_list;
                                    while (p_curr) {
                                        if (p_curr == &win_file_manager) {
                                            if (p_prev) {
                                                p_prev->next = p_curr->next;
                                                p_curr->next = window_list;
                                                window_list = p_curr;
                                            }
                                            break;
                                        }
                                        p_prev = p_curr;
                                        p_curr = p_curr->next;
                                    }
                                }
                            }
                        }
                    }
                } else {
                    dragged_window->x = mouse_x - dragged_window->drag_offset_x;
                    dragged_window->y = mouse_y - dragged_window->drag_offset_y;
                    
                    if (dragged_window->x < -dragged_window->width + 50) dragged_window->x = -dragged_window->width + 50;
                    if (dragged_window->x > (int)fb->width - 50) dragged_window->x = (int)fb->width - 50;
                    if (dragged_window->y < 0) dragged_window->y = 0;
                    if (dragged_window->y > (int)fb->height - 30) dragged_window->y = (int)fb->height - 30;
                }
            } else {
                if (dragged_window) {
                    dragged_window->is_dragging = 0;
                    dragged_window = NULL;
                }
            }
            
            graphics_compose();
            break;
    }
}




uint64_t interrupt_handler(struct regs* r) {
    if (r->int_no == 44) {
        uint8_t status = inb(0x64);
        if ((status & 0x20) == 0x20) {
            uint8_t mouse_data = inb(0x60);
            mouse_handler_byte(mouse_data);
        }
        outb(0xA0, 0x20); // Slave PIC EOI
        outb(0x20, 0x20); // Master PIC EOI
        return (uint64_t)r;
    }
    
    if (r->int_no == 32) {
        timer_ticks++;
        write_serial("[Timer] Tick!\n");
        outb(0x20, 0x20); // Master PIC EOI
        
        if (timer_ticks % 18 == 0) {
            graphics_compose();
        }
        
        if (timer_ticks % 5 == 0) {
            return schedule((uint64_t)r);
        }
        return (uint64_t)r;
    }
    
    // Exception Handler
    if (r->int_no < 32) {
        write_serial("[INT] Exception occurred. System halted.\n");
        write_serial("Vector: "); write_serial_hex(r->int_no); write_serial("\n");
        write_serial("RIP:    "); write_serial_hex(r->rip);    write_serial("\n");
        write_serial("CS:     "); write_serial_hex(r->cs);     write_serial("\n");
        write_serial("RSP:    "); write_serial_hex(r->rsp);    write_serial("\n");
        write_serial("RFLAGS: "); write_serial_hex(r->rflags); write_serial("\n");
        write_serial("RAX:    "); write_serial_hex(r->rax);    write_serial("\n");
        write_serial("RBX:    "); write_serial_hex(r->rbx);    write_serial("\n");
        write_serial("RCX:    "); write_serial_hex(r->rcx);    write_serial("\n");
        write_serial("RDX:    "); write_serial_hex(r->rdx);    write_serial("\n");
        write_serial("RBP:    "); write_serial_hex(r->rbp);    write_serial("\n");
        write_serial("RSI:    "); write_serial_hex(r->rsi);    write_serial("\n");
        write_serial("RDI:    "); write_serial_hex(r->rdi);    write_serial("\n");
        write_serial("ERR:    "); write_serial_hex(r->err_code); write_serial("\n");
        for (;;) {
            __asm__ volatile("hlt");
        }
    }
    return (uint64_t)r;
}

// ISR Assembly Hooks (Vector definitions mapped to common handler stub)
__asm__(
    ".global isr0\n\t"
    "isr0:\n\t"
    "pushq $0\n\t"
    "pushq $0\n\t"
    "jmp isr_common_stub\n\t"
    
    ".global isr8\n\t"
    "isr8:\n\t"
    "pushq $8\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr13\n\t"
    "isr13:\n\t"
    "pushq $13\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr14\n\t"
    "isr14:\n\t"
    "pushq $14\n\t"
    "jmp isr_common_stub\n\t"

    ".global isr32\n\t"
    "isr32:\n\t"
    "pushq $0\n\t"
    "pushq $32\n\t"
    "jmp isr_common_stub\n\t"
    
    ".global isr44\n\t"
    "isr44:\n\t"
    "pushq $0\n\t"
    "pushq $44\n\t"
    "jmp isr_common_stub\n\t"
    
    "isr_common_stub:\n\t"
    "pushq %r15; pushq %r14; pushq %r13; pushq %r12\n\t"
    "pushq %r11; pushq %r10; pushq %r9; pushq %r8\n\t"
    "pushq %rdi; pushq %rsi; pushq %rbp; pushq %rdx\n\t"
    "pushq %rcx; pushq %rbx; pushq %rax\n\t"
    "movq %rsp, %rdi\n\t"
    "call interrupt_handler\n\t"
    "movq %rax, %rsp\n\t"
    "popq %rax; popq %rbx; popq %rcx; popq %rdx\n\t"
    "popq %rbp; popq %rsi; popq %rdi; popq %r8\n\t"
    "popq %r9; popq %r10; popq %r11; popq %r12\n\t"
    "popq %r13; popq %r14; popq %r15\n\t"
    "addq $16, %rsp\n\t"
    "iretq\n\t"
);

extern void isr0();
extern void isr8();
extern void isr13();
extern void isr14();
extern void isr32();
extern void isr44();

void idt_init() {
    ip.limit = (sizeof(struct idt_entry) * 256) - 1;
    ip.base = (uint64_t)&idt;
    
    for (int i = 0; i < 256; i++) {
        idt_set_gate(i, 0, 0, 0);
    }
    
    idt_set_gate(0, (uint64_t)isr0, 0x08, 0x8E);
    idt_set_gate(8, (uint64_t)isr8, 0x08, 0x8E);
    idt_set_gate(13, (uint64_t)isr13, 0x08, 0x8E);
    idt_set_gate(14, (uint64_t)isr14, 0x08, 0x8E);
    idt_set_gate(32, (uint64_t)isr32, 0x08, 0x8E);
    idt_set_gate(44, (uint64_t)isr44, 0x08, 0x8E);
    
    // Remap PIC offsets
    outb(0x20, 0x11);
    outb(0xA0, 0x11);
    outb(0x21, 0x20); // Master vector 32 (IRQ 0-7)
    outb(0xA1, 0x28); // Slave vector 40 (IRQ 8-15)
    outb(0x21, 0x04);
    outb(0xA1, 0x02);
    outb(0x21, 0x01);
    outb(0xA1, 0x01);
    
    // Mask all interrupts except Master PIC IRQ0 (Timer), IRQ2 (Cascade to Slave), and Slave PIC IRQ12 (Mouse)
    // Master PIC: ~(1 | 4) = ~5 = 0xFA
    outb(0x21, 0xFA);
    // Slave PIC: ~(0x10) = ~16 = 0xEF
    outb(0xA1, 0xEF);
    
    __asm__ volatile("lidt (%0)" : : "r"(&ip));
    write_serial("[IDT] IDT populated with vectors.\n");
}

// --- MSR Helper Functions ---
static inline uint64_t rdmsr(uint32_t msr) {
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((uint64_t)high << 32) | low;
}

static inline void wrmsr(uint32_t msr, uint64_t val) {
    uint32_t low = (uint32_t)val;
    uint32_t high = (uint32_t)(val >> 32);
    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(msr));
}

// --- Syscall variables and entry/exit mechanics ---
volatile uint64_t tmp_user_rsp = 0;
// Unused hardcoded tasks removed. User-space programs are loaded from disk now.

__asm__(
    ".global syscall_entry\n\t"
    "syscall_entry:\n\t"
    "movq %rsp, tmp_user_rsp(%rip)\n\t"
    "movq kernel_syscall_stack_top(%rip), %rsp\n\t"
    
    // Construct interrupt regs struct layout on stack
    "pushq $0x1B\n\t"                  // User SS (0x1B)
    "pushq tmp_user_rsp(%rip)\n\t"     // User RSP
    "pushq %r11\n\t"                   // User RFLAGS
    "pushq $0x23\n\t"                  // User CS (0x23)
    "pushq %rcx\n\t"                   // User RIP
    "pushq $0\n\t"                     // Err
    "pushq $0x80\n\t"                  // Syscall pseudo Int No
    
    "pushq %r15; pushq %r14; pushq %r13; pushq %r12\n\t"
    "pushq %r11; pushq %r10; pushq %r9; pushq %r8\n\t"
    "pushq %rdi; pushq %rsi; pushq %rbp; pushq %rdx\n\t"
    "pushq %rcx; pushq %rbx; pushq %rax\n\t"
    
    "movq %rsp, %rdi\n\t"
    "call syscall_handler\n\t"
    
    "popq %rax; popq %rbx; popq %rcx; popq %rdx\n\t"
    "popq %rbp; popq %rsi; popq %rdi; popq %r8\n\t"
    "popq %r9; popq %r10; popq %r11; popq %r12\n\t"
    "popq %r13; popq %r14; popq %r15\n\t"
    
    "addq $16, %rsp\n\t"               // Skip int_no, err_code
    
    "popq %rcx\n\t"                    // Restore User RIP
    "addq $8, %rsp\n\t"                // Skip User CS
    "popq %r11\n\t"                    // Restore User RFLAGS
    "popq %rsp\n\t"                    // Restore User RSP
    "sysretq\n\t"
);

void syscall_handler(struct regs* r) {
    uint64_t syscall_num = r->rax;
    
    if (syscall_num == 1) { // sys_write
        const char* str = (const char*)r->rdi;
        write_serial("[Syscall] sys_write: ");
        write_serial(str);
        write_serial("\n");
        printk("[Ring 3 Syscall] %s\n", str);
        r->rax = 0;
    }
    else if (syscall_num == 2) { // sys_exit
        write_serial("[Syscall] sys_exit: program exited cleanly.\n");
        if (current_process) {
            current_process->state = TASK_BLOCKED;
        }
        __asm__ volatile("sti");
        for (;;) {
            __asm__ volatile("hlt");
        }
    }
    else if (syscall_num == 3) { // sys_open(const char* path)
        const char* path = (const char*)r->rdi;
        if (!path || !current_process) {
            r->rax = -1;
            return;
        }
        while (*path == '/' || *path == '\\') path++;
        
        char name[9] = {0};
        char ext[4] = {0};
        int idx = 0;
        while (*path && *path != '.' && idx < 8) {
            name[idx++] = *path++;
        }
        while (*path && *path != '.') path++;
        if (*path == '.') {
            path++;
            idx = 0;
            while (*path && idx < 3) {
                ext[idx++] = *path++;
            }
        }
        
        uint32_t cluster = 0;
        uint32_t size = 0;
        if (!fat32_find_file(name, ext, &cluster, &size)) {
            r->rax = -1;
            return;
        }
        
        // Find empty fd slot
        int fd = -1;
        for (int i = 0; i < MAX_FD; i++) {
            if (!current_process->fds[i].is_open) {
                fd = i;
                break;
            }
        }
        
        if (fd == -1) {
            r->rax = -1;
            return;
        }
        
        current_process->fds[fd].start_cluster = cluster;
        current_process->fds[fd].size = size;
        current_process->fds[fd].offset = 0;
        current_process->fds[fd].is_open = 1;
        
        r->rax = fd;
        write_serial("[Syscall] sys_open: opened fd ");
        write_serial_hex(fd);
        write_serial("\n");
    }
    else if (syscall_num == 4) { // sys_read(int fd, void* buf, size_t count)
        int fd = (int)r->rdi;
        void* buf = (void*)r->rsi;
        size_t count = (size_t)r->rdx;
        
        if (!current_process || fd < 0 || fd >= MAX_FD || !current_process->fds[fd].is_open || !buf) {
            r->rax = -1;
            return;
        }
        
        file_t* f = &current_process->fds[fd];
        if (f->offset >= f->size) {
            r->rax = 0;
            return;
        }
        
        uint32_t to_read = count;
        if (f->offset + to_read > f->size) {
            to_read = f->size - f->offset;
        }
        
        uint8_t* temp = (uint8_t*)kmalloc(f->size);
        if (!temp) {
            r->rax = -1;
            return;
        }
        
        uint32_t read_bytes = fat32_read_file(f->start_cluster, f->size, temp);
        if (read_bytes != f->size) {
            kfree(temp);
            r->rax = -1;
            return;
        }
        
        memcpy(buf, temp + f->offset, to_read);
        
        f->offset += to_read;
        kfree(temp);
        r->rax = to_read;
        
        write_serial("[Syscall] sys_read: read ");
        write_serial_hex(to_read);
        write_serial(" bytes from fd ");
        write_serial_hex(fd);
        write_serial("\n");
    }
    else if (syscall_num == 5) { // sys_close(int fd)
        int fd = (int)r->rdi;
        if (!current_process || fd < 0 || fd >= MAX_FD || !current_process->fds[fd].is_open) {
            r->rax = -1;
            return;
        }
        
        current_process->fds[fd].is_open = 0;
        r->rax = 0;
        write_serial("[Syscall] sys_close: closed fd ");
        write_serial_hex(fd);
        write_serial("\n");
    }
    else {
        write_serial("[Syscall] Unknown syscall triggered!\n");
        r->rax = -1;
    }
}

#define IA32_EFER   0xC0000080
#define IA32_STAR   0xC0000081
#define IA32_LSTAR  0xC0000082
#define IA32_FMASK  0xC0000084

extern void syscall_entry();

void syscall_init() {
    uint64_t efer = rdmsr(IA32_EFER);
    efer |= 1; // SCE
    wrmsr(IA32_EFER, efer);
    
    wrmsr(IA32_LSTAR, (uint64_t)syscall_entry);
    
    // User Base (0x13 -> SS=0x1B, CS=0x23), Kernel Base (0x08)
    uint64_t star = ((uint64_t)0x0013 << 48) | ((uint64_t)0x0008 << 32);
    wrmsr(IA32_STAR, star);
    
    wrmsr(IA32_FMASK, 0x200); // Mask IF (disable interrupts)
    write_serial("[Syscall] MSRs initialized.\n");
}

void enter_user_mode(uintptr_t entry_point, uintptr_t user_stack) {
    __asm__ volatile("cli");
    
    // SS: 0x1B (User Data, RPL 3), CS: 0x23 (User Code, RPL 3)
    __asm__ volatile(
        "mov $0x1B, %%cx\n\t"
        "mov %%cx, %%ds\n\t"
        "mov %%cx, %%es\n\t"
        "mov %%cx, %%fs\n\t"
        "mov %%cx, %%gs\n\t"
        "pushq $0x1B\n\t"
        "pushq %1\n\t"
        "pushq $0x202\n\t" // EFLAGS with IF enabled
        "pushq $0x23\n\t"
        "pushq %0\n\t"
        "iretq\n\t"
        :
        : "r"(entry_point), "r"(user_stack)
        : "rcx", "memory"
    );
}

static void halt(void);

void setup_and_enter_user() {
    printk("[Kernel] Spawning processes from HELLO.ELF on disk...\n");
    write_serial("[Kernel] Spawning Task A from HELLO.ELF\n");
    process_t* proc_a = spawn_elf_process("HELLO", "ELF");
    if (!proc_a) {
        printk("[Kernel ERROR] Failed to spawn Task A from HELLO.ELF!\n");
        halt();
    }
    
    write_serial("[Kernel] Spawning Task B from HELLO.ELF\n");
    process_t* proc_b = spawn_elf_process("HELLO", "ELF");
    if (!proc_b) {
        printk("[Kernel ERROR] Failed to spawn Task B from HELLO.ELF!\n");
        halt();
    }
    
    // Add B to scheduler queue
    add_to_queue(proc_b);
    
    proc_a->state = TASK_RUNNING;
    current_process = proc_a;
    
    tss.rsp0 = (uint64_t)proc_a->kernel_stack + KERNEL_STACK_SIZE;
    kernel_syscall_stack_top = tss.rsp0;
    
    printk("[Kernel] Starting isolated multitask scheduler. Swapping CR3 to Task A...\n");
    
    // Switch CPU to Task A's page table root
    __asm__ volatile("mov %0, %%cr3" : : "r"(proc_a->cr3));
    
    uintptr_t entry_point = 0x400000;
    uintptr_t user_stack = 0x700000 + 4088;
    
    enter_user_mode(entry_point, user_stack);
}

// --- Halt Helper ---
static void halt(void) {
    __asm__ volatile ("cli");
    for (;;) {
        __asm__ volatile ("hlt");
    }
}

// --- Kernel Entry Point ---
void kmain(void) {
    init_serial();
    write_serial("\r\n[PROXIMA OS] COM1 Serial Port initialized.\r\n");

    if (LIMINE_BASE_REVISION_SUPPORTED == 0) {
        write_serial("[PROXIMA OS] [ERROR] Base revision mismatch!\r\n");
        halt();
    }

    if (framebuffer_request.response == NULL || framebuffer_request.response->framebuffer_count < 1) {
        write_serial("[PROXIMA OS] [ERROR] Framebuffer request failed!\r\n");
        halt();
    }
    fb = framebuffer_request.response->framebuffers[0];
    
    if (memmap_request.response == NULL) {
        write_serial("[PROXIMA OS] [ERROR] Memory map request failed!\r\n");
        halt();
    }

    // Initialize scrolling debug console terminal
    term_clear();
    printk("PROXIMA OS V2 -- Kernel Initializing...\n");
    printk("--------------------------------------------------\n");

    // Initialize Memory Managers
    printk("[Kernel] Initializing physical memory bitmap...\n");
    pmm_init(memmap_request.response);
    
    printk("[Kernel] Mapping first 4GB to HHDM offset...\n");
    vmm_init();
    
    printk("[Kernel] Initializing kernel heap allocator...\n");
    kheap_init();
    
    // Diagnostic heap tests
    write_serial("[Heap Test] Performing dynamic allocation checks...\n");
    void* ptr_a = kmalloc(128);
    void* ptr_b = kmalloc(256);
    void* ptr_c = kmalloc(512);
    write_serial(" - Allocated: A="); write_serial_hex((uint64_t)ptr_a);
    write_serial(", B="); write_serial_hex((uint64_t)ptr_b);
    write_serial(", C="); write_serial_hex((uint64_t)ptr_c);
    write_serial("\n");
    
    kfree(ptr_b);
    write_serial(" - Freed B. Re-allocating D (128 bytes, should fit in B's space)\n");
    void* ptr_d = kmalloc(128);
    write_serial(" - Allocated: D="); write_serial_hex((uint64_t)ptr_d); write_serial("\n");
    
    kfree(ptr_a);
    kfree(ptr_d); // Coalesce A and B/D
    kfree(ptr_c); // Coalesce C
    
    write_serial(" - All blocks freed. Allocating large block (1024 bytes) to test coalescing...\n");
    void* ptr_e = kmalloc(1024);
    write_serial(" - Allocated: E="); write_serial_hex((uint64_t)ptr_e); write_serial("\n");
    kfree(ptr_e);
    write_serial("[Heap Test] Dynamic allocation checks complete.\n");
    
    // Initialize GDT and IDT
    printk("[Kernel] Setting up GDT and IDT descriptors...\n");
    gdt_init();
    idt_init();
    
    // Initialize Syscall Interface
    printk("[Kernel] Configuring system call interfaces...\n");
    syscall_init();

    // Initialize GUI Backbuffer (Double Buffering)
    init_backbuffer();

    // Initialize AHCI SATA controller
    printk("[Kernel] Initializing AHCI SATA controller...\n");
    ahci_init();

    // Test read sector 0 (MBR)
    if (ahci_found) {
        void* test_phys = pmm_alloc_page();
        if (test_phys) {
            uint16_t* test_buf = (uint16_t*)((uint64_t)test_phys + HHDM_OFFSET);
            printk("[Kernel] Testing AHCI read on LBA 0...\n");
            if (ahci_read(0, 1, test_buf)) {
                printk("[Kernel] AHCI LBA 0 OK. Sig=0x%x\n", (unsigned int)test_buf[255]);
            } else {
                printk("[Kernel] AHCI read LBA 0 failed!\n");
            }
            pmm_free_page(test_phys);
        }

        // Initialize FAT32 file system
        printk("[Kernel] Initializing FAT32 file system...\n");
        if (fat32_init()) {
            printk("[Kernel] FAT32 initialized. Listing root directory...\n");
            fat32_list_root();

            // Test: find KERNEL.ELF
            uint32_t k_cluster = 0, k_size = 0;
            if (fat32_find_file("KERNEL", "ELF", &k_cluster, &k_size)) {
                printk("[Kernel] KERNEL.ELF found: cluster=%x size=%x\n",
                       (unsigned int)k_cluster, (unsigned int)k_size);

                // Read first 16 bytes of KERNEL.ELF to verify ELF magic
                uint8_t* elf_buf = (uint8_t*)kmalloc(k_size);
                if (elf_buf) {
                    uint32_t bytes_read = fat32_read_file(k_cluster, k_size, elf_buf);
                    printk("[Kernel] Read %u bytes from KERNEL.ELF\n", bytes_read);
                    if (bytes_read >= 4 && elf_buf[0] == 0x7F &&
                        elf_buf[1] == 'E' && elf_buf[2] == 'L' && elf_buf[3] == 'F') {
                        printk("[Kernel] ELF magic verified!\n");
                        write_serial("[FS] ELF magic OK: 7F 45 4C 46\n");
                    } else {
                        printk("[Kernel] ELF magic mismatch!\n");
                    }
                    kfree(elf_buf);
                }
            } else {
                printk("[Kernel] KERNEL.ELF not found!\n");
            }
        } else {
            printk("[Kernel] FAT32 init failed!\n");
        }
    }

    // Initialize PS/2 Mouse auxiliary device
    mouse_init();

    // Enable hardware interrupts
    printk("[Kernel] Activating CPU interrupts (sti)...\n");
    __asm__ volatile("sti");

    // Launch User Space task (Ring 3)
    setup_and_enter_user();

    halt();
}

