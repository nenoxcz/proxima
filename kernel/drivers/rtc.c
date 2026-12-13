// CMOS real-time clock (the battery clock on every PC). Read only: the
// date is for file times and the `date` command.
#include <stdint.h>
#include "io.h"
#include "rtc.h"
#include "spinlock.h"

static spinlock_t rtc_lock = SPINLOCK_INIT;

static uint8_t cmos(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}

static uint8_t bcd(uint8_t v) { return (uint8_t)((v & 0x0F) + (v >> 4) * 10); }

static void read_raw(rtc_time_t* t) {
    while (cmos(0x0A) & 0x80) __asm__ volatile("pause");   // update in progress
    t->sec = cmos(0x00);
    t->min = cmos(0x02);
    t->hour = cmos(0x04);
    t->day = cmos(0x07);
    t->month = cmos(0x08);
    t->year = cmos(0x09);
}

void rtc_read(rtc_time_t* out) {
    uint64_t fl = spin_lock_irqsave(&rtc_lock);
    rtc_time_t a, b;
    // Read twice until both agree, so a tick in the middle cannot mix two
    // different seconds
    do {
        read_raw(&a);
        read_raw(&b);
    } while (a.sec != b.sec || a.min != b.min || a.hour != b.hour ||
             a.day != b.day || a.month != b.month || a.year != b.year);
    uint8_t regb = cmos(0x0B);
    spin_unlock_irqrestore(&rtc_lock, fl);

    int pm = b.hour & 0x80;
    b.hour &= 0x7F;
    if (!(regb & 0x04)) {           // BCD
        b.sec = bcd((uint8_t)b.sec);
        b.min = bcd((uint8_t)b.min);
        b.hour = bcd((uint8_t)b.hour);
        b.day = bcd((uint8_t)b.day);
        b.month = bcd((uint8_t)b.month);
        b.year = bcd((uint8_t)b.year);
    }
    if (!(regb & 0x02)) {           // 12-hour clock
        if (b.hour == 12) b.hour = 0;
        if (pm) b.hour += 12;
    }
    b.year += 2000;
    *out = b;
}

uint16_t rtc_fat_date(const rtc_time_t* t) {
    uint32_t y = t->year < 1980 ? 0 : t->year - 1980;
    return (uint16_t)((y << 9) | (t->month << 5) | t->day);
}

uint16_t rtc_fat_time(const rtc_time_t* t) {
    return (uint16_t)((t->hour << 11) | (t->min << 5) | (t->sec / 2));
}
