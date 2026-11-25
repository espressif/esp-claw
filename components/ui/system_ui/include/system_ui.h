/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <stdbool.h>

#include "esp_err.h"
#include "system_ui_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the system UI, display session, event task and overlays
 *
 *        Idempotent when already started. Rolls back partial initialization on error.
 *
 * @param[in] config  Optional UI configuration, or NULL for defaults
 *
 * @return
 *       - ESP_OK                 On success, or already started
 *       - ESP_ERR_NO_MEM         Out of memory or task/queue creation failed
 *       - ESP_ERR_INVALID_STATE  Display handle is NULL or resolution is invalid
 *       - ESP_ERR_TIMEOUT        Timed out acquiring internal lock
 *       - Others                 Error from display_service, vibration init, or UI creation
 */
esp_err_t system_ui_start(const system_ui_config_t *config);

/**
 * @brief Stop the system UI and tear down its event task, LVGL views and display session
 */
void system_ui_stop(void);

/**
 * @brief Cooperatively shut down the system UI within a timeout
 *
 *        Signals the UI event task to stop and waits up to timeout_ms before tearing down
 *        the UI. On timeout, retains the task and view for a later retry.
 *
 * @param[in] timeout_ms  Maximum wait time for the event task to exit, in milliseconds
 *
 * @return
 *       - ESP_OK           On success
 *       - ESP_ERR_TIMEOUT  Event task did not exit in time
 *       - Others           Error from display_service_lock() during teardown
 */
esp_err_t system_ui_quiesce(uint32_t timeout_ms);

/**
 * @brief Check whether the system UI is currently started
 *
 * @return
 *       - true   Display service and system UI are both running
 *       - false  Stopped or display service lock unavailable
 */
bool system_ui_is_started(void);

/**
 * @brief Switch the display to the system UI home screen
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  System UI is not started, or an exclusive display session is active
 *       - Others                 Error from display_service_lock()
 */
esp_err_t system_ui_show_home(void);

/**
 * @brief Rebuild the home screen immediately, or defer until any exclusive display session exits
 *
 * @return
 *       - ESP_OK                 Home screen reloaded, or reload deferred
 *       - ESP_ERR_INVALID_STATE  System UI is not started
 *       - Others                 Error from display_service_lock() or home screen creation
 */
esp_err_t system_ui_reload_home(void);

/**
 * @brief Register launcher and task-panel integration callbacks
 *
 * @param[in] callbacks  Callback table
 * @param[in] user_ctx   Opaque context passed to all callbacks
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    callbacks is NULL
 *       - ESP_ERR_INVALID_STATE  System UI is not started
 *       - ESP_ERR_NO_MEM         Failed to create callback mutex
 *       - ESP_ERR_TIMEOUT        Timed out acquiring callback mutex
 */
esp_err_t system_ui_set_callbacks(const system_ui_callbacks_t *callbacks, void *user_ctx);

/**
 * @brief Queue a network state update for the system UI home screen
 *
 *        Copies all borrowed strings before queuing to the UI event task.
 *
 * @param[in] state  Current network state snapshot
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    state is NULL
 *       - ESP_ERR_INVALID_STATE  System UI is not started or event queue is unavailable
 *       - ESP_ERR_TIMEOUT        Event queue remained full past the internal wait limit
 */
esp_err_t system_ui_update_network(const system_ui_network_state_t *state);

/**
 * @brief Show or hide the system activity overlay
 *
 * @param[in] active  True to show and animate the overlay, false to hide and pause it
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  System UI or overlay is not ready
 *       - Others                 Error from display_service_lock()
 */
esp_err_t system_ui_set_activity(bool active);

/**
 * @brief Show or hide the running-tasks overlay panel
 *
 * @param[in] visible  True to show the task panel, false to hide it
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  System UI or task panel is not ready
 *       - Others                 Error from display_service_lock()
 */
esp_err_t system_ui_show_task_panel(bool visible);

/**
 * @brief Request an asynchronous refresh of the task panel contents
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  System UI or task panel is not ready
 *       - Others                 Error from display_service_lock()
 */
esp_err_t system_ui_refresh_tasks(void);

/**
 * @brief Trigger a short haptic click feedback pulse if supported by the board
 */
void system_ui_click_feedback(void);

#ifdef __cplusplus
}
#endif
