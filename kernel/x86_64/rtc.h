#ifndef STARSTRUCK_RTC_H
#define STARSTRUCK_RTC_H

#include <stdint.h>

/*
 * The PC's clock (the CMOS real-time clock) and the taskbar's time and
 * date. The kernel reads the clock's registers; everything here is plain
 * arithmetic so it can be tested on the host.
 */

/* CMOS register numbers, as read through ports 0x70/0x71. */
#define STARSTRUCK_RTC_SECONDS 0x00U
#define STARSTRUCK_RTC_MINUTES 0x02U
#define STARSTRUCK_RTC_HOURS 0x04U
#define STARSTRUCK_RTC_DAY 0x07U
#define STARSTRUCK_RTC_MONTH 0x08U
#define STARSTRUCK_RTC_YEAR 0x09U
#define STARSTRUCK_RTC_STATUS_A 0x0AU
#define STARSTRUCK_RTC_STATUS_B 0x0BU
/* Status A bit 7: the clock is updating; wait before reading. */
#define STARSTRUCK_RTC_UPDATING 0x80U
/* Status B: values are binary (not BCD), and hours run 0-23. */
#define STARSTRUCK_RTC_BINARY 0x04U
#define STARSTRUCK_RTC_24_HOUR 0x02U

struct starstruck_rtc_time {
    uint16_t year;   /* 2000-2099 */
    uint8_t month;   /* 1-12 */
    uint8_t day;     /* 1-31 */
    uint8_t hour;    /* 0-23 */
    uint8_t minute;  /* 0-59 */
    uint8_t second;  /* 0-59 */
};

/*
 * The raw registers as read: seconds, minutes, hours, day, month, year
 * (two digits) and status B. Returns 1 and fills `out` when they make a
 * real date and time, else 0 (a clock with a flat battery can hold
 * nonsense).
 */
struct starstruck_rtc_raw {
    uint8_t second, minute, hour, day, month, year, status_b;
};
int starstruck_rtc_decode(const struct starstruck_rtc_raw *raw,
    struct starstruck_rtc_time *out);

/* Days in `month` of `year` (leap years counted), 0 for a bad month. */
uint32_t starstruck_rtc_days_in_month(uint32_t year, uint32_t month);

/*
 * Move `time` by `seconds` (negative goes back), across days, months and
 * years. Used for the time since the clock was read and the time zone.
 */
void starstruck_rtc_add_seconds(struct starstruck_rtc_time *time,
    int64_t seconds);

/* 0 for Sunday through 6 for Saturday. */
uint32_t starstruck_rtc_weekday(const struct starstruck_rtc_time *time);

/*
 * The taskbar's two lines, as Windows shows them in US English:
 * "7:42 PM" and "12/21/2026". `out` needs 9 and 11 bytes; returns the
 * length written.
 */
#define STARSTRUCK_RTC_TIME_TEXT 9U
#define STARSTRUCK_RTC_DATE_TEXT 11U
uint32_t starstruck_rtc_format_time(const struct starstruck_rtc_time *time,
    char *out);
uint32_t starstruck_rtc_format_date(const struct starstruck_rtc_time *time,
    char *out);

#endif
