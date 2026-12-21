#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rtc.h"

static struct starstruck_rtc_time at(uint32_t y, uint32_t mo, uint32_t d,
    uint32_t h, uint32_t mi, uint32_t s)
{
    struct starstruck_rtc_time t = {(uint16_t)y, (uint8_t)mo, (uint8_t)d,
        (uint8_t)h, (uint8_t)mi, (uint8_t)s};
    return t;
}

static int same(const struct starstruck_rtc_time *a, uint32_t y, uint32_t mo,
    uint32_t d, uint32_t h, uint32_t mi, uint32_t s)
{
    return a->year == y && a->month == mo && a->day == d && a->hour == h &&
        a->minute == mi && a->second == s;
}

int main(void)
{
    struct starstruck_rtc_time t;
    char text[16];

    /* BCD in 24-hour mode (what QEMU and most PCs use). */
    {
        struct starstruck_rtc_raw raw = {0x42, 0x07, 0x19, 0x21, 0x12, 0x26,
            STARSTRUCK_RTC_24_HOUR};
        assert(starstruck_rtc_decode(&raw, &t));
        assert(same(&t, 2026U, 12U, 21U, 19U, 7U, 42U));
    }
    /* Binary values, 12-hour mode with the PM bit; 12 AM is midnight. */
    {
        struct starstruck_rtc_raw raw = {5, 30, 0x80 | 7, 29, 2, 24,
            STARSTRUCK_RTC_BINARY};
        assert(starstruck_rtc_decode(&raw, &t));
        assert(same(&t, 2024U, 2U, 29U, 19U, 30U, 5U));
        raw.hour = 12;
        assert(starstruck_rtc_decode(&raw, &t) && t.hour == 0U);
        raw.hour = 0x80 | 12;
        assert(starstruck_rtc_decode(&raw, &t) && t.hour == 12U);
        raw.hour = 0;
        assert(!starstruck_rtc_decode(&raw, &t));
    }
    /* Nonsense from a flat battery is refused. */
    {
        struct starstruck_rtc_raw raw = {0x42, 0x07, 0x19, 0x30, 0x02, 0x26,
            STARSTRUCK_RTC_24_HOUR};
        assert(!starstruck_rtc_decode(&raw, &t)); /* 30 February */
        raw.day = 0x00;
        assert(!starstruck_rtc_decode(&raw, &t));
        raw.day = 0x01;
        raw.month = 0x13;
        assert(!starstruck_rtc_decode(&raw, &t));
        raw.month = 0x01;
        raw.minute = 0x60;
        assert(!starstruck_rtc_decode(&raw, &t));
        raw.minute = 0x00;
        raw.hour = 0x24;
        assert(!starstruck_rtc_decode(&raw, &t));
        assert(!starstruck_rtc_decode(0, &t));
    }

    assert(starstruck_rtc_days_in_month(2024U, 2U) == 29U);
    assert(starstruck_rtc_days_in_month(2026U, 2U) == 28U);
    assert(starstruck_rtc_days_in_month(2000U, 2U) == 29U);
    assert(starstruck_rtc_days_in_month(2100U, 2U) == 28U);
    assert(starstruck_rtc_days_in_month(2026U, 13U) == 0U);

    /* Across midnight, a month and a year, both ways. */
    t = at(2026U, 12U, 31U, 23U, 59U, 30U);
    starstruck_rtc_add_seconds(&t, 45);
    assert(same(&t, 2027U, 1U, 1U, 0U, 0U, 15U));
    starstruck_rtc_add_seconds(&t, -45);
    assert(same(&t, 2026U, 12U, 31U, 23U, 59U, 30U));
    t = at(2024U, 2U, 28U, 22U, 0U, 0U);
    starstruck_rtc_add_seconds(&t, 3 * 3600);
    assert(same(&t, 2024U, 2U, 29U, 1U, 0U, 0U));
    starstruck_rtc_add_seconds(&t, 24 * 3600);
    assert(same(&t, 2024U, 3U, 1U, 1U, 0U, 0U));
    /* A time zone west of UTC goes back to yesterday. */
    t = at(2026U, 3U, 1U, 2U, 15U, 0U);
    starstruck_rtc_add_seconds(&t, -300 * 60);
    assert(same(&t, 2026U, 2U, 28U, 21U, 15U, 0U));
    /* Mumbai's half hour. */
    t = at(2026U, 12U, 21U, 19U, 45U, 0U);
    starstruck_rtc_add_seconds(&t, 330 * 60);
    assert(same(&t, 2026U, 12U, 22U, 1U, 15U, 0U));
    /* A long way: 400 days. */
    t = at(2025U, 1U, 1U, 0U, 0U, 0U);
    starstruck_rtc_add_seconds(&t, 400LL * 86400);
    assert(same(&t, 2026U, 2U, 5U, 0U, 0U, 0U));
    /* It never goes before the clock's first year. */
    t = at(2000U, 1U, 1U, 0U, 0U, 5U);
    starstruck_rtc_add_seconds(&t, -3600);
    assert(same(&t, 2000U, 1U, 1U, 0U, 0U, 0U));

    /* 21 December 2026 is a Monday; 1 January 2000 was a Saturday. */
    t = at(2026U, 12U, 21U, 0U, 0U, 0U);
    assert(starstruck_rtc_weekday(&t) == 1U);
    t = at(2000U, 1U, 1U, 0U, 0U, 0U);
    assert(starstruck_rtc_weekday(&t) == 6U);
    t = at(2024U, 2U, 29U, 0U, 0U, 0U);
    assert(starstruck_rtc_weekday(&t) == 4U);

    /* The taskbar's text. */
    t = at(2026U, 12U, 21U, 19U, 7U, 42U);
    assert(starstruck_rtc_format_time(&t, text) == 7U);
    assert(strcmp(text, "7:07 PM") == 0);
    assert(starstruck_rtc_format_date(&t, text) == 10U);
    assert(strcmp(text, "12/21/2026") == 0);
    t = at(2026U, 1U, 5U, 0U, 0U, 0U);
    starstruck_rtc_format_time(&t, text);
    assert(strcmp(text, "12:00 AM") == 0);
    starstruck_rtc_format_date(&t, text);
    assert(strcmp(text, "1/5/2026") == 0);
    t = at(2026U, 1U, 5U, 12U, 59U, 0U);
    starstruck_rtc_format_time(&t, text);
    assert(strcmp(text, "12:59 PM") == 0);
    t = at(2026U, 1U, 5U, 11U, 9U, 0U);
    assert(starstruck_rtc_format_time(&t, text) == 8U);
    assert(strcmp(text, "11:09 AM") == 0);
    assert(strlen(text) < STARSTRUCK_RTC_TIME_TEXT);
    assert(starstruck_rtc_format_time(0, text) == 0U);

    puts("x86-64 PC clock (RTC) tests passed");
    return 0;
}
