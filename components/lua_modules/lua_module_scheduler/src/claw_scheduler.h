/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_event.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CLAW_SCHEDULER_ID_LEN 64
#define CLAW_SCHEDULER_EXPR_LEN 64
#define CLAW_SCHEDULER_EVENT_TYPE_LEN 32
#define CLAW_SCHEDULER_EVENT_KEY_LEN 96
#define CLAW_SCHEDULER_CHANNEL_LEN 16
#define CLAW_SCHEDULER_CHAT_ID_LEN 96
#define CLAW_SCHEDULER_CONTENT_TYPE_LEN 24
#define CLAW_SCHEDULER_SESSION_POLICY_LEN 24
#define CLAW_SCHEDULER_TEXT_LEN 256
#define CLAW_SCHEDULER_PAYLOAD_LEN 512

typedef enum {
    CLAW_SCHEDULER_ITEM_ONCE = 0,
    CLAW_SCHEDULER_ITEM_INTERVAL = 1,
    CLAW_SCHEDULER_ITEM_CRON = 2,
} claw_scheduler_item_kind_t;

typedef enum {
    CLAW_SCHEDULER_STATUS_SCHEDULED = 0,
    CLAW_SCHEDULER_STATUS_PAUSED = 1,
    CLAW_SCHEDULER_STATUS_RUNNING = 2,
    CLAW_SCHEDULER_STATUS_COMPLETED = 3,
    CLAW_SCHEDULER_STATUS_ERROR = 4,
    CLAW_SCHEDULER_STATUS_DISABLED = 5,
} claw_scheduler_status_t;

typedef struct {
    char id[CLAW_SCHEDULER_ID_LEN];
    bool enabled;
    claw_scheduler_item_kind_t kind;
    int64_t start_at_ms;
    int64_t end_at_ms;
    int64_t interval_ms;
    char cron_expr[CLAW_SCHEDULER_EXPR_LEN];
    char event_type[CLAW_SCHEDULER_EVENT_TYPE_LEN];
    char event_key[CLAW_SCHEDULER_EVENT_KEY_LEN];
    char source_channel[CLAW_SCHEDULER_CHANNEL_LEN];
    char chat_id[CLAW_SCHEDULER_CHAT_ID_LEN];
    char content_type[CLAW_SCHEDULER_CONTENT_TYPE_LEN];
    char session_policy[CLAW_SCHEDULER_SESSION_POLICY_LEN];
    char text[CLAW_SCHEDULER_TEXT_LEN];
    char payload_json[CLAW_SCHEDULER_PAYLOAD_LEN];
    int max_runs;
} claw_scheduler_item_t;

typedef struct {
    claw_scheduler_item_t item;
    claw_scheduler_status_t status;
    int64_t next_fire_ms;
    int64_t last_fire_ms;
    int64_t last_success_ms;
    int run_count;
    int missed_count;
    esp_err_t last_error_code;
} claw_scheduler_snapshot_t;

typedef esp_err_t (*claw_scheduler_publish_fn)(const claw_event_t *event, void *ctx);

typedef struct {
    const char *schedules_path;
    const char *recovery_schedules_path;
    uint32_t tick_ms;
    uint32_t max_items;
    uint32_t task_stack_size;
    UBaseType_t task_priority;
    BaseType_t task_core;
    claw_scheduler_publish_fn publish_event;
    void *publish_ctx;
    bool persist_after_fire;
    bool await_completion; // Publish acceptance leaves RUNNING until complete_event().
} claw_scheduler_config_t;

// Recommended task limits; paths, callbacks and completion policy stay explicit.
#define CLAW_SCHEDULER_DEFAULT_CONFIG()                                                                                \
    {                                                                                                                  \
        .tick_ms = 1000, .max_items = 32, .task_stack_size = 6144, .task_priority = 5, .task_core = tskNO_AFFINITY,    \
    }

typedef struct claw_scheduler_t *claw_scheduler_handle_t;

#define CLAW_SCHEDULER_MAX_ITEMS 128

// Host serializes lifecycle calls; callbacks and their context outlive the service.
esp_err_t claw_scheduler_create(const claw_scheduler_config_t *config, claw_scheduler_handle_t *out);
esp_err_t claw_scheduler_delete(claw_scheduler_handle_t handle);
esp_err_t claw_scheduler_start(claw_scheduler_handle_t handle);
esp_err_t claw_scheduler_stop(claw_scheduler_handle_t handle, uint32_t wait_ms);
esp_err_t claw_scheduler_reload(claw_scheduler_handle_t handle);
esp_err_t claw_scheduler_add(claw_scheduler_handle_t handle, const claw_scheduler_item_t *item);
esp_err_t claw_scheduler_update(claw_scheduler_handle_t handle, const claw_scheduler_item_t *item);
esp_err_t claw_scheduler_remove(claw_scheduler_handle_t handle, const char *id);
esp_err_t claw_scheduler_enable(claw_scheduler_handle_t handle, const char *id, bool enabled);
esp_err_t claw_scheduler_pause(claw_scheduler_handle_t handle, const char *id);
esp_err_t claw_scheduler_resume(claw_scheduler_handle_t handle, const char *id);
// Host result bridge reports route/action completion, not an Agent turn or remote delivery.
// Supports inline completion during publish. Duplicate/unknown receipts return not-found.
esp_err_t claw_scheduler_complete_event(claw_scheduler_handle_t handle, const char *event_id, esp_err_t result);
esp_err_t claw_scheduler_trigger_now(claw_scheduler_handle_t handle, const char *id);
esp_err_t claw_scheduler_get_snapshot(claw_scheduler_handle_t handle, const char *id, claw_scheduler_snapshot_t *out);
esp_err_t claw_scheduler_list(claw_scheduler_handle_t handle, claw_scheduler_snapshot_t *items, size_t capacity, size_t *count);
esp_err_t claw_scheduler_list_json(claw_scheduler_handle_t handle, char **out_json);
esp_err_t claw_scheduler_get_state_json(claw_scheduler_handle_t handle, const char *id, char **out_json);
// Allocated JSON results belong to the caller and must be freed.
esp_err_t claw_scheduler_parse_item_json_string(const char *json, claw_scheduler_item_t *item);
esp_err_t claw_scheduler_handle_time_sync(claw_scheduler_handle_t handle);

#ifdef __cplusplus
}
#endif
