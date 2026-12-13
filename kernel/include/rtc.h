#ifndef PROXIMA_RTC_H
#define PROXIMA_RTC_H
#include <stdint.h>

// CMOS real-time clock (drivers/rtc.c), in the clock's own time (UTC on QEMU)
typedef struct {
    uint16_t year;
    uint16_t month, day, hour, min, sec;
} rtc_time_t;

void rtc_read(rtc_time_t* out);
uint16_t rtc_fat_date(const rtc_time_t* t);
uint16_t rtc_fat_time(const rtc_time_t* t);

#endif
