/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_scheduler_cron.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "claw_scheduler.h"

#define CRON_FIELD_COUNT       5
#define CRON_MONTH_COUNT       12
#define CRON_WDAY_COUNT        7
#define CRON_WDAY_SUNDAY_ALIAS 7
#define CRON_SEARCH_YEARS      28    /* Full Gregorian weekday and leap-year cycle */
#define CRON_MS_PER_SECOND     1000LL
#define CRON_SECONDS_PER_MIN   60LL
#define CRON_SEPARATORS        " \t"
#define CRON_BIT(value)        (UINT64_C(1) << (value))

typedef enum {
    CRON_MINUTE,
    CRON_HOUR,
    CRON_MDAY,
    CRON_MONTH,
    CRON_WDAY,
} cron_field_t;

typedef struct {
    int min;
    int max;
    const char *const *names;  /*!< Optional names mapping to min, min + 1, ... */
    int name_count;
} cron_field_desc_t;

static const char *const s_month_names[CRON_MONTH_COUNT] = {
    "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec",
};

static const char *const s_wday_names[CRON_WDAY_COUNT] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};

static const cron_field_desc_t s_fields[CRON_FIELD_COUNT] = {
    [CRON_MINUTE] = {0, 59, NULL, 0},
    [CRON_HOUR] = {0, 23, NULL, 0},
    [CRON_MDAY] = {1, 31, NULL, 0},
    [CRON_MONTH] = {1, CRON_MONTH_COUNT, s_month_names, CRON_MONTH_COUNT},
    [CRON_WDAY] = {0, CRON_WDAY_SUNDAY_ALIAS, s_wday_names, CRON_WDAY_COUNT},
};

static const struct {
    const char *name;
    const char *expr;
} s_macros[] = {
    {"@yearly", "0 0 1 1 *"},
    {"@annually", "0 0 1 1 *"},
    {"@monthly", "0 0 1 * *"},
    {"@weekly", "0 0 * * 0"},
    {"@daily", "0 0 * * *"},
    {"@midnight", "0 0 * * *"},
    {"@hourly", "0 * * * *"},
};

/* Longest possible month, so leap-day rules stay valid. */
static const uint8_t s_month_max_days[CRON_MONTH_COUNT] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

static bool cron_parse_number(const char *text, int min_value, int max_value, int *out)
{
    int value = 0;

    if (!text[0]) {
        return false;
    }
    for (const char *p = text; *p; ++p) {
        if (!isdigit((unsigned char) * p)) {
            return false;
        }
        value = value * 10 + (*p - '0');
        if (value > max_value) {
            return false;
        }
    }
    if (value < min_value) {
        return false;
    }
    *out = value;
    return true;
}

static bool cron_parse_value(const char *text, const cron_field_desc_t *field, int *out)
{
    if (field->names && isalpha((unsigned char)text[0])) {
        for (int i = 0; i < field->name_count; i++) {
            if (strcasecmp(text, field->names[i]) == 0) {
                *out = field->min + i;
                return true;
            }
        }
        return false;
    }
    return cron_parse_number(text, field->min, field->max, out);
}

/* One list item: `*`, `V` or `A-B`, optionally followed by `/STEP`; `V/STEP` runs to the field maximum. */
static bool cron_parse_item(char *item, const cron_field_desc_t *field, uint64_t *allowed)
{
    int first = field->min;
    int last = field->max;
    int step = 1;
    char *slash = strchr(item, '/');

    if (slash) {
        *slash = '\0';
        if (!cron_parse_number(slash + 1, 1, field->max - field->min + 1, &step)) {
            return false;
        }
    }
    if (strcmp(item, "*") != 0) {
        char *dash = strchr(item, '-');
        if (dash) {
            *dash = '\0';
            if (!cron_parse_value(item, field, &first) || !cron_parse_value(dash + 1, field, &last) || first > last) {
                return false;
            }
        } else {
            if (!cron_parse_value(item, field, &first)) {
                return false;
            }
            last = slash ? field->max : first;
        }
    }
    for (int value = first; value <= last; value += step) {
        *allowed |= CRON_BIT(value);
    }
    return true;
}

/* A field is a comma-separated list of items; empty items are rejected. */
static bool cron_parse_field(char *token, const cron_field_desc_t *field, uint64_t *allowed)
{
    for (char *item = token;;) {
        char *comma = strchr(item, ',');
        if (comma) {
            *comma = '\0';
        }
        if (!cron_parse_item(item, field, allowed)) {
            return false;
        }
        if (!comma) {
            return true;
        }
        item = comma + 1;
    }
}

static const char *cron_find_macro(const char *name)
{
    for (size_t i = 0; i < sizeof(s_macros) / sizeof(s_macros[0]); i++) {
        if (strcasecmp(name, s_macros[i].name) == 0) {
            return s_macros[i].expr;
        }
    }
    return NULL;
}

/* Restricted day-of-week matches in every month, so only a lone day-of-month can be unreachable. */
bool claw_scheduler_cron_can_fire(const claw_scheduler_cron_t *cron)
{
    if (!cron) {
        return false;
    }
    if (cron->mday_star || !cron->wday_star) {
        return true;
    }
    for (int month = 1; month <= CRON_MONTH_COUNT; month++) {
        if ((cron->month & CRON_BIT(month)) && (cron->mday & (CRON_BIT(s_month_max_days[month - 1] + 1) - 1))) {
            return true;
        }
    }
    return false;
}

bool claw_scheduler_cron_parse(const char *expr, claw_scheduler_cron_t *out)
{
    char buf[CLAW_SCHEDULER_EXPR_LEN];
    char *save = NULL;
    uint64_t masks[CRON_FIELD_COUNT] = {0};
    bool stars[CRON_FIELD_COUNT] = {0};
    int index = 0;

    if (!expr || !out || strlcpy(buf, expr, sizeof(buf)) >= sizeof(buf)) {
        return false;
    }
    char *token = strtok_r(buf, CRON_SEPARATORS, &save);
    if (token && token[0] == '@') {
        const char *macro = cron_find_macro(token);
        if (!macro || strtok_r(NULL, CRON_SEPARATORS, &save)) {
            return false;
        }
        strlcpy(buf, macro, sizeof(buf));
        token = strtok_r(buf, CRON_SEPARATORS, &save);
    }
    for (; token && index < CRON_FIELD_COUNT; token = strtok_r(NULL, CRON_SEPARATORS, &save), index++) {
        stars[index] = token[0] == '*';
        if (!cron_parse_field(token, &s_fields[index], &masks[index])) {
            return false;
        }
    }
    if (index != CRON_FIELD_COUNT || token) {
        return false;
    }
    // Day-of-week 7 is an alias of Sunday (0).
    if (masks[CRON_WDAY] & CRON_BIT(CRON_WDAY_SUNDAY_ALIAS)) {
        masks[CRON_WDAY] = (masks[CRON_WDAY] & ~CRON_BIT(CRON_WDAY_SUNDAY_ALIAS)) | CRON_BIT(0);
    }

    *out = (claw_scheduler_cron_t) {
        .minute = masks[CRON_MINUTE],
        .hour = (uint32_t)masks[CRON_HOUR],
        .mday = (uint32_t)masks[CRON_MDAY],
        .month = (uint16_t)masks[CRON_MONTH],
        .wday = (uint8_t)masks[CRON_WDAY],
        .mday_star = stars[CRON_MDAY],
        .wday_star = stars[CRON_WDAY],
    };
    return true;
}

static bool cron_day_matches(const claw_scheduler_cron_t *cron, const struct tm *tm)
{
    const bool mday = cron->mday & CRON_BIT(tm->tm_mday);
    const bool wday = cron->wday & CRON_BIT(tm->tm_wday);

    // When both day fields are restricted, either one matching is enough.
    return (cron->mday_star || cron->wday_star) ? (mday && wday) : (mday || wday);
}

bool claw_scheduler_cron_next(const claw_scheduler_cron_t *cron, int64_t anchor_ms, int64_t *out_next_ms)
{
    if (!cron || !out_next_ms || anchor_ms < 0) {
        return false;
    }
    const time_t start = (time_t)(anchor_ms / CRON_MS_PER_SECOND / CRON_SECONDS_PER_MIN * CRON_SECONDS_PER_MIN +
                                  CRON_SECONDS_PER_MIN);
    struct tm tm;
    if (!localtime_r(&start, &tm)) {
        return false;
    }

    // Walk local calendar fields from coarse to fine; mktime normalizes overflow and DST gaps.
    const int last_year = tm.tm_year + CRON_SEARCH_YEARS;
    while (tm.tm_year <= last_year) {
        if (!(cron->month & CRON_BIT(tm.tm_mon + 1))) {
            tm.tm_mon++;
            tm.tm_mday = 1;
            tm.tm_hour = 0;
            tm.tm_min = 0;
        } else if (!cron_day_matches(cron, &tm)) {
            tm.tm_mday++;
            tm.tm_hour = 0;
            tm.tm_min = 0;
        } else if (!(cron->hour & CRON_BIT(tm.tm_hour))) {
            tm.tm_hour++;
            tm.tm_min = 0;
        } else if (!(cron->minute & CRON_BIT(tm.tm_min))) {
            tm.tm_min++;
        } else {
            const time_t match = mktime(&tm);
            if (match == (time_t) -1) {
                return false;
            }
            if ((int64_t)match * CRON_MS_PER_SECOND > anchor_ms) {
                *out_next_ms = (int64_t)match * CRON_MS_PER_SECOND;
                return true;
            }
            // A repeated wall-clock minute after a DST fall-back is not a new match.
            tm.tm_min++;
        }
        tm.tm_isdst = -1;
        if (mktime(&tm) == (time_t) -1) {
            return false;
        }
    }
    return false;
}
