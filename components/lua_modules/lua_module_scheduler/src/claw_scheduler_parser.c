/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_scheduler_internal.h"

#include <string.h>
#include <sys/time.h>

#include "claw_scheduler_cron.h"

int64_t claw_scheduler_now_ms(void)
{
    struct timeval tv = {0};

    gettimeofday(&tv, NULL);
    return ((int64_t)tv.tv_sec * 1000LL) + (tv.tv_usec / 1000LL);
}

bool claw_scheduler_item_terminated(const claw_scheduler_item_t *item)
{
#define TERMINATED(field) (memchr(item->field, 0, sizeof(item->field)) != NULL)
    return TERMINATED(id) && TERMINATED(event_key) && TERMINATED(event_type) && TERMINATED(cron_expr) &&
           TERMINATED(source_channel) && TERMINATED(chat_id) && TERMINATED(content_type) &&
           TERMINATED(session_policy) && TERMINATED(text) && TERMINATED(payload_json);
#undef TERMINATED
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
    if (!claw_scheduler_item_terminated(item)) {
        return ESP_ERR_INVALID_SIZE;
    }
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
        claw_scheduler_cron_t cron;
        if (!claw_scheduler_cron_parse(item->cron_expr, &cron)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }

    return ESP_OK;
}

/* Stricter than load-time validation so definitions saved by older firmware still load. */
esp_err_t claw_scheduler_validate_new_item(const claw_scheduler_item_t *item)
{
    esp_err_t err = claw_scheduler_validate_item(item);
    if (err == ESP_OK && item->kind == CLAW_SCHEDULER_ITEM_CRON) {
        claw_scheduler_cron_t cron;
        if (!claw_scheduler_cron_parse(item->cron_expr, &cron) || !claw_scheduler_cron_can_fire(&cron)) {
            err = ESP_ERR_INVALID_ARG;
        }
    }
    return err;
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
    case CLAW_SCHEDULER_ITEM_CRON: {
        claw_scheduler_cron_t cron;
        if (!claw_scheduler_cron_parse(item->cron_expr, &cron) || !claw_scheduler_cron_next(&cron, anchor_ms, &next_fire_ms)) {
            return ESP_FAIL;
        }
        break;
    }
    default:
        return ESP_ERR_INVALID_ARG;
    }

    if (next_fire_ms > 0 && item->end_at_ms > 0 && next_fire_ms > item->end_at_ms) {
        next_fire_ms = -1;
    }

    *out_next_fire_ms = next_fire_ms;
    return ESP_OK;
}
