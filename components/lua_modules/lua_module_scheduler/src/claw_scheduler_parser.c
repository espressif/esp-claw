/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_scheduler_internal.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

static bool claw_scheduler_parse_cron_field(const char *token,
                                            int min_value,
                                            int max_value,
                                            uint64_t *allowed)
{
    int value;
    int step;

    if (!token || !token[0] || !allowed) {
        return false;
    }

    if (strcmp(token, "*") == 0) {
        for (value = min_value; value <= max_value; value++) {
            *allowed |= UINT64_C(1) << value;
        }
        return true;
    }

    if (strncmp(token, "*/", 2) == 0) {
        const char *digits = token + 2;
        if (!*digits) {
            return false;
        }
        for (const char *p = digits; *p; ++p) {
            if (!isdigit((unsigned char) * p)) {
                return false;
            }
        }
        char *end;
        errno = 0;
        long parsed = strtol(digits, &end, 10);
        if (errno || *end || parsed > max_value - min_value + 1 || parsed <= 0) {
            return false;
        }
        step = (int)parsed;
        if (step <= 0) {
            return false;
        }
        for (value = min_value; value <= max_value; value++) {
            if (((value - min_value) % step) == 0) {
                *allowed |= UINT64_C(1) << value;
            }
        }
        return true;
    }

    for (const char *p = token; *p; ++p) {
        if (!isdigit((unsigned char) * p)) {
            return false;
        }
    }

    char *end;
    errno = 0;
    long parsed = strtol(token, &end, 10);
    if (errno || *end || parsed < min_value || parsed > max_value) {
        return false;
    }
    value = (int)parsed;
    if (value < min_value || value > max_value) {
        return false;
    }
    *allowed |= UINT64_C(1) << value;
    return true;
}

typedef struct {
    uint64_t minute;
    uint64_t hour;
    uint64_t mday;
    uint64_t month;
    uint64_t wday;
} claw_scheduler_cron_spec_t;

static bool claw_scheduler_parse_cron_expr(const char *expr, claw_scheduler_cron_spec_t *out)
{
    char buf[CLAW_SCHEDULER_EXPR_LEN];
    char *save = NULL;
    char *token = NULL;
    const int mins[5][2] = {
        {0, 59},
        {0, 23},
        {1, 31},
        {1, 12},
        {0, 6},
    };
    uint64_t *fields[5] = {
        &out->minute,
        &out->hour,
        &out->mday,
        &out->month,
        &out->wday,
    };
    int index = 0;

    if (!expr || !expr[0] || !out) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    strlcpy(buf, expr, sizeof(buf));

    token = strtok_r(buf, " \t", &save);
    while (token && index < 5) {
        if (!claw_scheduler_parse_cron_field(token, mins[index][0], mins[index][1], fields[index])) {
            return false;
        }
        index++;
        token = strtok_r(NULL, " \t", &save);
    }

    return index == 5 && token == NULL;
}

static bool claw_scheduler_compute_next_cron_fire(const claw_scheduler_item_t *item,
                                                  int64_t anchor_ms,
                                                  int64_t *out_next_fire_ms)
{
    claw_scheduler_cron_spec_t spec;
    int64_t candidate_ms;
    int i;

    if (!item || !out_next_fire_ms || !claw_scheduler_parse_cron_expr(item->cron_expr, &spec)) {
        return false;
    }

    candidate_ms = (anchor_ms / 60000LL) * 60000LL + 60000LL;
    for (i = 0; i < 525600; i++) {
        time_t seconds = (time_t)(candidate_ms / 1000LL);
        struct tm tm_info = {0};

        if (!localtime_r(&seconds, &tm_info)) {
            return false;
        }

        if ((spec.minute & (UINT64_C(1) << (tm_info.tm_min))) &&
                (spec.hour & (UINT64_C(1) << (tm_info.tm_hour))) &&
                (spec.mday & (UINT64_C(1) << (tm_info.tm_mday))) &&
                (spec.month & (UINT64_C(1) << (tm_info.tm_mon + 1))) &&
                (spec.wday & (UINT64_C(1) << (tm_info.tm_wday)))) {
            *out_next_fire_ms = candidate_ms;
            return true;
        }
        candidate_ms += 60000LL;
    }

    return false;
}

int64_t claw_scheduler_now_ms(void)
{
    struct timeval tv = {0};

    gettimeofday(&tv, NULL);
    return ((int64_t)tv.tv_sec * 1000LL) + (tv.tv_usec / 1000LL);
}

void claw_scheduler_apply_defaults(claw_scheduler_item_t *item)
{
    if (!item) {
        return;
    }

    if (!item->event_type[0]) {
        strlcpy(item->event_type, "schedule", sizeof(item->event_type));
    }
    if (!item->source_channel[0]) {
        strlcpy(item->source_channel, "time", sizeof(item->source_channel));
    }
    if (!item->content_type[0]) {
        strlcpy(item->content_type, "trigger", sizeof(item->content_type));
    }
    if (!item->session_policy[0]) {
        strlcpy(item->session_policy, "trigger", sizeof(item->session_policy));
    }
    if (!item->payload_json[0]) {
        strlcpy(item->payload_json, "{}", sizeof(item->payload_json));
    }
    if (!item->event_key[0]) {
        strlcpy(item->event_key, item->id, sizeof(item->event_key));
    }
}

esp_err_t claw_scheduler_validate_item(const claw_scheduler_item_t *item)
{
    if (!item || !item->id[0] || !item->event_key[0] || !item->event_type[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (item->start_at_ms < 0 || item->end_at_ms < 0 || item->interval_ms < 0 || item->max_runs < 0 ||
            item->start_at_ms > INT64_C(253402300799999) || item->end_at_ms > INT64_C(253402300799999) ||
            item->interval_ms > INT64_C(253402300799999) ||
            (item->end_at_ms && item->end_at_ms < item->start_at_ms)) {
        return ESP_ERR_INVALID_ARG;
    }
#define CHECK_TEXT(field) if (!memchr(item->field, 0, sizeof(item->field))) return ESP_ERR_INVALID_SIZE
    CHECK_TEXT(id); CHECK_TEXT(event_key); CHECK_TEXT(event_type); CHECK_TEXT(cron_expr); CHECK_TEXT(source_channel);
    CHECK_TEXT(chat_id); CHECK_TEXT(content_type); CHECK_TEXT(session_policy); CHECK_TEXT(text); CHECK_TEXT(payload_json);
#undef CHECK_TEXT
    if (!claw_scheduler_payload_valid(item->payload_json)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(item->session_policy, "trigger") && strcmp(item->session_policy, "chat") &&
            strcmp(item->session_policy, "global") && strcmp(item->session_policy, "ephemeral") &&
            strcmp(item->session_policy, "nosave")) {
        return ESP_ERR_INVALID_ARG;
    }
    switch (item->kind) {
    case CLAW_SCHEDULER_ITEM_ONCE:
        if (item->start_at_ms <= 0) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case CLAW_SCHEDULER_ITEM_INTERVAL:
        if (item->interval_ms <= 0) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case CLAW_SCHEDULER_ITEM_CRON:
        claw_scheduler_cron_spec_t spec;
        if (!claw_scheduler_parse_cron_expr(item->cron_expr, &spec)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }

    return ESP_OK;
}

esp_err_t claw_scheduler_compute_next_fire(const claw_scheduler_item_t *item,
                                           int64_t anchor_ms,
                                           int run_count,
                                           int64_t *out_next_fire_ms)
{
    int64_t next_fire_ms = -1;

    if (!item || !out_next_fire_ms || anchor_ms < 0 ||
            anchor_ms > INT64_C(253402300799999) || run_count < 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!item->enabled) {
        *out_next_fire_ms = -1;
        return ESP_OK;
    }
    if (item->max_runs > 0 && run_count >= item->max_runs) {
        *out_next_fire_ms = -1;
        return ESP_OK;
    }

    switch (item->kind) {
    case CLAW_SCHEDULER_ITEM_ONCE:
        next_fire_ms = item->start_at_ms;
        if (run_count > 0 || anchor_ms >= next_fire_ms) {
            next_fire_ms = -1;
        }
        break;
    case CLAW_SCHEDULER_ITEM_INTERVAL:
        if (item->start_at_ms > 0) {
            next_fire_ms = item->start_at_ms;
            if (next_fire_ms <= anchor_ms) {
                int64_t steps = (anchor_ms - next_fire_ms) / item->interval_ms + 1;
                if (steps > (INT64_MAX - next_fire_ms) / item->interval_ms) {
                    return ESP_ERR_INVALID_ARG;
                }
                next_fire_ms += steps * item->interval_ms;
            }
        } else {
            if (anchor_ms > INT64_MAX - item->interval_ms) {
                return ESP_ERR_INVALID_ARG;
            }
            next_fire_ms = anchor_ms + item->interval_ms;
        }
        break;
    case CLAW_SCHEDULER_ITEM_CRON:
        if (!claw_scheduler_compute_next_cron_fire(item, anchor_ms, &next_fire_ms)) {
            return ESP_FAIL;
        }
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }

    if (next_fire_ms > 0 && item->end_at_ms > 0 && next_fire_ms > item->end_at_ms) {
        next_fire_ms = -1;
    }

    *out_next_fire_ms = next_fire_ms;
    return ESP_OK;
}
