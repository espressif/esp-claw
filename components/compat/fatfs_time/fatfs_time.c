/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include <sys/_tz_structs.h>

#define TM_YEAR_BASE      1900
#define FAT_YEAR_BASE_TM  80

uint32_t __wrap_get_fattime(void);

static bool tz_is_dst(const __tzinfo_type *tz, time_t now, int utc_year)
{
    /* Rules are valid only for the year newlib last computed; tzset()/localtime() refresh them. */
    if (!_daylight || tz->__tzyear != utc_year) {
        return false;
    }
    if (tz->__tznorth) {
        return now >= tz->__tzrule[0].change && now < tz->__tzrule[1].change;
    }
    return now >= tz->__tzrule[0].change || now < tz->__tzrule[1].change;
}

/*
 * FATFS calls this with its volume lock held. It must not use localtime_r(): newlib's tzset()
 * takes the env lock, which ESP-IDF shares with the stdio lock held by fclose() across VFS close.
 * The newlib timezone state is read without TZ_LOCK; a concurrent tzset() only skews one timestamp.
 */
uint32_t __wrap_get_fattime(void)
{
    time_t now = time(NULL);
    struct tm tmr;

    gmtime_r(&now, &tmr);
    const __tzinfo_type *tz = __gettzinfo();
    time_t local = now - tz->__tzrule[tz_is_dst(tz, now, tmr.tm_year + TM_YEAR_BASE) ? 1 : 0].offset;
    gmtime_r(&local, &tmr);

    int year = tmr.tm_year < FAT_YEAR_BASE_TM ? 0 : tmr.tm_year - FAT_YEAR_BASE_TM;
    return ((uint32_t)year << 25)
           | ((uint32_t)(tmr.tm_mon + 1) << 21)
           | ((uint32_t)tmr.tm_mday << 16)
           | ((uint32_t)tmr.tm_hour << 11)
           | ((uint32_t)tmr.tm_min << 5)
           | ((uint32_t)tmr.tm_sec >> 1);
}
