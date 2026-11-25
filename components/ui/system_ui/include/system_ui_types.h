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

/**
 * @brief Maximum task title length in bytes, including NUL terminator
 */
#define SYSTEM_UI_TASK_TITLE_LEN 48

/**
 * @brief Maximum task status string length in bytes, including NUL terminator
 */
#define SYSTEM_UI_TASK_STATUS_LEN 20

/**
 * @brief Maximum task detail string length in bytes, including NUL terminator
 */
#define SYSTEM_UI_TASK_DETAIL_LEN 192

/**
 * @brief Maximum task identifier length in bytes, including NUL terminator
 */
#define SYSTEM_UI_TASK_ID_LEN 32

/**
 * @brief Current runtime phase of the agent displayed by the home UI
 */
typedef enum {
    SYSTEM_UI_AGENT_NOT_READY, /*!< Agent service is not ready */
    SYSTEM_UI_AGENT_IDLE,      /*!< Agent is idle */
    SYSTEM_UI_AGENT_WORKING,   /*!< Agent is actively executing a turn */
    SYSTEM_UI_AGENT_WAITING,   /*!< Agent is waiting for an external response */
} system_ui_agent_phase_t;

/**
 * @brief Outcome of the most recent completed agent turn
 */
typedef enum {
    SYSTEM_UI_AGENT_RESULT_NONE,        /*!< No completed turn yet */
    SYSTEM_UI_AGENT_RESULT_SUCCEEDED,   /*!< Last turn succeeded */
    SYSTEM_UI_AGENT_RESULT_FAILED,      /*!< Last turn failed */
    SYSTEM_UI_AGENT_RESULT_CANCELLED,   /*!< Last turn was cancelled */
    SYSTEM_UI_AGENT_RESULT_INTERRUPTED, /*!< Last turn was interrupted */
} system_ui_agent_result_t;

/**
 * @brief Snapshot of agent activity polled by the system UI
 */
typedef struct {
    system_ui_agent_phase_t phase;        /*!< Current agent execution phase */
    system_ui_agent_result_t last_result; /*!< Outcome of the last completed turn */
    uint32_t completion_seq;              /*!< Monotonic sequence number incremented on turn completion */
    int64_t completed_at_us;              /*!< Completion timestamp in esp_timer_get_time() microseconds */
} system_ui_agent_activity_t;

/**
 * @brief Callback polled by the home screen to sample current agent activity
 *
 * @note Invoked under the LVGL lock. Must read a snapshot without waiting or calling LVGL.
 *       The owner must keep user_ctx alive until the system UI is quiesced.
 *
 * @param[out] out       Populated agent activity snapshot
 * @param[in]  user_ctx  Opaque context registered in system_ui_config_t
 *
 * @return ESP_OK when out was populated, or an error code otherwise
 */
typedef esp_err_t (*system_ui_agent_activity_cb_t)(system_ui_agent_activity_t *out, void *user_ctx);

/**
 * @brief Startup configuration for system_ui_start()
 */
typedef struct {
    uint32_t buffer_lines;                          /*!< LVGL draw buffer height in lines (0 uses default) */
    uint32_t tick_ms;                               /*!< LVGL tick period in milliseconds (0 uses default) */
    uint32_t task_period_ms;                        /*!< Maximum LVGL task period in milliseconds (0 uses default) */
    const char *font_path;                          /*!< Path to UI font asset, or NULL for default */
    uint32_t font_size;                             /*!< UI font size in pixels (0 uses default) */
    system_ui_agent_activity_cb_t get_agent_activity; /*!< Optional agent activity polling callback */
    void *agent_activity_ctx;                       /*!< User context passed to get_agent_activity */
} system_ui_config_t;

/**
 * @brief Network state displayed by the system UI
 */
typedef struct {
    bool sta_connected;      /*!< True when Wi-Fi station has an IP address */
    const char *ap_ssid;     /*!< SoftAP SSID, or NULL if unavailable */
    const char *sta_ssid;    /*!< Station SSID, or NULL if unavailable */
    const char *sta_ip;      /*!< Station IPv4 address string, or NULL if unavailable */
    const char *ap_ip;       /*!< SoftAP IPv4 address string, or NULL if unavailable */
    const char *ap_password; /*!< SoftAP password; NULL if AP credentials are unavailable, empty string for an open AP */
} system_ui_network_state_t;

/**
 * @brief Launcher entry selected by the user
 */
typedef struct {
    const char *id;        /*!< Application or item identifier */
    const char *title;     /*!< Display title */
    const char *action;    /*!< Action identifier to execute */
    const char *args_json; /*!< Optional JSON arguments string, or NULL */
} system_ui_launcher_item_t;

/**
 * @brief Running-task entry shown in the task panel
 */
typedef struct {
    char id[SYSTEM_UI_TASK_ID_LEN];         /*!< NUL-terminated task identifier */
    char title[SYSTEM_UI_TASK_TITLE_LEN];   /*!< NUL-terminated task title */
    char status[SYSTEM_UI_TASK_STATUS_LEN]; /*!< NUL-terminated task status label */
    char detail[SYSTEM_UI_TASK_DETAIL_LEN]; /*!< NUL-terminated task detail text */
} system_ui_task_item_t;

/**
 * @brief Callback invoked on the UI event task when a launcher item is selected
 *
 * @param[in] item      Selected launcher item descriptor (borrowed for the callback duration)
 * @param[in] user_ctx  Opaque context registered with system_ui_set_callbacks()
 */
typedef void (*system_ui_launcher_select_cb_t)(const system_ui_launcher_item_t *item, void *user_ctx);

/**
 * @brief Callback invoked on the UI event task to populate active task entries
 *
 * @param[out] out       Caller-provided array to fill with task items
 * @param[in]  max       Maximum number of items that fit in out
 * @param[in]  user_ctx  Opaque context registered with system_ui_set_callbacks()
 *
 * @return Number of task items written into out (clamped to max)
 */
typedef size_t (*system_ui_tasks_provider_cb_t)(system_ui_task_item_t *out, size_t max, void *user_ctx);

/**
 * @brief Callback invoked on the UI event task to stop a single task
 *
 * @param[in] task_id   NUL-terminated identifier of the task to stop
 * @param[in] user_ctx  Opaque context registered with system_ui_set_callbacks()
 *
 * @return ESP_OK on success, or an error code
 */
typedef esp_err_t (*system_ui_task_action_cb_t)(const char *task_id, void *user_ctx);

/**
 * @brief Callback invoked on the UI event task to stop all active tasks
 *
 * @param[in] user_ctx  Opaque context registered with system_ui_set_callbacks()
 *
 * @return ESP_OK on success, or an error code
 */
typedef esp_err_t (*system_ui_tasks_stop_all_cb_t)(void *user_ctx);

/**
 * @brief Integration callbacks registered via system_ui_set_callbacks()
 */
typedef struct {
    system_ui_launcher_select_cb_t on_launcher_select; /*!< Invoked when a launcher item is tapped */
    system_ui_tasks_provider_cb_t get_tasks;           /*!< Supplies current tasks for the task panel */
    system_ui_task_action_cb_t on_stop_task;           /*!< Invoked to stop an individual task */
    system_ui_tasks_stop_all_cb_t on_stop_all_tasks;   /*!< Invoked to stop all tasks */
} system_ui_callbacks_t;

#ifdef __cplusplus
}
#endif
