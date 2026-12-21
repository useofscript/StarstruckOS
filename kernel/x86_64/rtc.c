#include "rtc.h"

static uint32_t from_bcd(uint8_t value, int binary)
{
    return binary ? value : (uint32_t)(value >> 4) * 10U + (value & 0x0FU);
}

uint32_t starstruck_rtc_days_in_month(uint32_t year, uint32_t month)
{
    static const uint8_t days[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (month < 1U || month > 12U)
        return 0U;
    if (month == 2U && ((year % 4U == 0U && year % 100U != 0U) ||
                        year % 400U == 0U))
        return 29U;
    return days[month - 1U];
}

int starstruck_rtc_decode(const struct starstruck_rtc_raw *raw,
    struct starstruck_rtc_time *out)
{
    int binary, pm;
    uint32_t hour, second, minute, day, month, year;
    if (raw == 0 || out == 0)
        return 0;
    binary = (raw->status_b & STARSTRUCK_RTC_BINARY) != 0U;
    /* In 12-hour mode, bit 7 of the hours byte says PM. */
    pm = (raw->status_b & STARSTRUCK_RTC_24_HOUR) == 0U &&
        (raw->hour & 0x80U) != 0U;
    hour = from_bcd((uint8_t)(raw->hour & 0x7FU), binary);
    if ((raw->status_b & STARSTRUCK_RTC_24_HOUR) == 0U) {
        if (hour < 1U || hour > 12U)
            return 0;
        hour = hour % 12U + (pm ? 12U : 0U);
    }
    second = from_bcd(raw->second, binary);
    minute = from_bcd(raw->minute, binary);
    day = from_bcd(raw->day, binary);
    month = from_bcd(raw->month, binary);
    year = 2000U + from_bcd(raw->year, binary);
    if (hour > 23U || minute > 59U || second > 59U || year > 2099U ||
        day < 1U || day > starstruck_rtc_days_in_month(year, month))
        return 0;
    out->year = (uint16_t)year;
    out->month = (uint8_t)month;
    out->day = (uint8_t)day;
    out->hour = (uint8_t)hour;
    out->minute = (uint8_t)minute;
    out->second = (uint8_t)second;
    return 1;
}

/*
 * Days since 1 January 1970 and back (Howard Hinnant's civil calendar
 * method, for the years this clock can hold).
 */
static int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d)
{
    int64_t era, yoe, doy, doe;
    y -= m <= 2U ? 1 : 0;
    era = y / 400;
    yoe = y - era * 400;
    doy = (153 * ((int64_t)m + (m > 2U ? -3 : 9)) + 2) / 5 + (int64_t)d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int64_t z, uint32_t *year, uint32_t *month,
    uint32_t *day)
{
    int64_t era, doe, yoe, y, doy, mp;
    z += 719468;
    era = z / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *day = (uint32_t)(doy - (153 * mp + 2) / 5 + 1);
    *month = (uint32_t)(mp < 10 ? mp + 3 : mp - 9);
    *year = (uint32_t)(y + (*month <= 2U ? 1 : 0));
}

void starstruck_rtc_add_seconds(struct starstruck_rtc_time *time,
    int64_t seconds)
{
    int64_t total, days, of_day;
    uint32_t year, month, day;
    if (time == 0)
        return;
    total = days_from_civil(time->year, time->month, time->day) * 86400 +
        (int64_t)time->hour * 3600 + (int64_t)time->minute * 60 +
        time->second + seconds;
    /* The clock holds 2000-2099; keep the result inside that. */
    if (total < days_from_civil(2000, 1U, 1U) * 86400)
        total = days_from_civil(2000, 1U, 1U) * 86400;
    days = total / 86400;
    of_day = total % 86400;
    civil_from_days(days, &year, &month, &day);
    time->year = (uint16_t)year;
    time->month = (uint8_t)month;
    time->day = (uint8_t)day;
    time->hour = (uint8_t)(of_day / 3600);
    time->minute = (uint8_t)(of_day / 60 % 60);
    time->second = (uint8_t)(of_day % 60);
}

uint32_t starstruck_rtc_weekday(const struct starstruck_rtc_time *time)
{
    /* 1 January 1970 was a Thursday (4); these days are all after it. */
    if (time == 0)
        return 0U;
    return (uint32_t)((days_from_civil(time->year, time->month, time->day) + 4)
        % 7);
}

static uint32_t put_number(char *out, uint32_t at, uint32_t value,
    uint32_t min_digits)
{
    char digits[5];
    uint32_t count = 0U;
    do {
        digits[count++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value != 0U && count < sizeof digits);
    while (count < min_digits && count < sizeof digits)
        digits[count++] = '0';
    while (count != 0U)
        out[at++] = digits[--count];
    return at;
}

uint32_t starstruck_rtc_format_time(const struct starstruck_rtc_time *time,
    char *out)
{
    uint32_t at = 0U, hour;
    if (time == 0 || out == 0)
        return 0U;
    hour = time->hour % 12U;
    at = put_number(out, at, hour == 0U ? 12U : hour, 1U);
    out[at++] = ':';
    at = put_number(out, at, time->minute, 2U);
    out[at++] = ' ';
    out[at++] = time->hour < 12U ? 'A' : 'P';
    out[at++] = 'M';
    out[at] = '\0';
    return at;
}

uint32_t starstruck_rtc_format_date(const struct starstruck_rtc_time *time,
    char *out)
{
    uint32_t at = 0U;
    if (time == 0 || out == 0)
        return 0U;
    at = put_number(out, at, time->month, 1U);
    out[at++] = '/';
    at = put_number(out, at, time->day, 1U);
    out[at++] = '/';
    at = put_number(out, at, time->year, 4U);
    out[at] = '\0';
    return at;
}
