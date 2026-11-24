/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYSTEM_UI_TASK_TITLE_LEN 48
#define SYSTEM_UI_TASK_STATUS_LEN 20
#define SYSTEM_UI_TASK_DETAIL_LEN 192
#define SYSTEM_UI_TASK_ID_LEN 32

typedef enum {
    SYSTEM_UI_AGENT_NOT_READY,
    SYSTEM_UI_AGENT_IDLE,
    SYSTEM_UI_AGENT_WORKING,
    SYSTEM_UI_AGENT_WAITING,
} system_ui_agent_phase_t;

typedef enum {
    SYSTEM_UI_AGENT_RESULT_NONE,
    SYSTEM_UI_AGENT_RESULT_SUCCEEDED,
    SYSTEM_UI_AGENT_RESULT_FAILED,
    SYSTEM_UI_AGENT_RESULT_CANCELLED,
    SYSTEM_UI_AGENT_RESULT_INTERRUPTED,
} system_ui_agent_result_t;

typedef struct {
    system_ui_agent_phase_t phase;
    system_ui_agent_result_t last_result;
    uint32_t completion_seq;
    int64_t completed_at_us;
} system_ui_agent_activity_t;

/* Invoked under the LVGL lock. Read a snapshot without waiting or calling LVGL.
 * The owner keeps user_ctx alive until the UI is quiesced. */
typedef esp_err_t (*system_ui_agent_activity_cb_t)(system_ui_agent_activity_t *out, void *user_ctx);

typedef struct {
    uint32_t buffer_lines;
    uint32_t tick_ms;
    uint32_t task_period_ms;
    const char *font_path;
    uint32_t font_size;
    system_ui_agent_activity_cb_t get_agent_activity;
    void *agent_activity_ctx;
} system_ui_config_t;

typedef struct {
    bool sta_connected;
    const char *ap_ssid;
    const char *sta_ssid;
    const char *sta_ip;
    const char *ap_ip;
    /* NULL if AP credentials are unavailable, empty for an open AP. */
    const char *ap_password;
} system_ui_network_state_t;

typedef struct {
    const char *id;
    const char *title;
    const char *action;
    const char *args_json;
} system_ui_launcher_item_t;

typedef struct {
    char id[SYSTEM_UI_TASK_ID_LEN];
    char title[SYSTEM_UI_TASK_TITLE_LEN];
    char status[SYSTEM_UI_TASK_STATUS_LEN];
    char detail[SYSTEM_UI_TASK_DETAIL_LEN];
} system_ui_task_item_t;

typedef void (*system_ui_launcher_select_cb_t)(const system_ui_launcher_item_t *item, void *user_ctx);
typedef size_t (*system_ui_tasks_provider_cb_t)(system_ui_task_item_t *out, size_t max, void *user_ctx);
typedef esp_err_t (*system_ui_task_action_cb_t)(const char *task_id, void *user_ctx);
typedef esp_err_t (*system_ui_tasks_stop_all_cb_t)(void *user_ctx);

typedef struct {
    system_ui_launcher_select_cb_t on_launcher_select;
    system_ui_tasks_provider_cb_t get_tasks;
    system_ui_task_action_cb_t on_stop_task;
    system_ui_tasks_stop_all_cb_t on_stop_all_tasks;
} system_ui_callbacks_t;

#ifdef __cplusplus
}
#endif
