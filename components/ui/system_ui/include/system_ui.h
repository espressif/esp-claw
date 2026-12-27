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
 * @brief Start the system UI, display session and event task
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
 *
 *        Uses a bounded cooperative shutdown. On timeout resources are retained for retry.
 *        Use system_ui_quiesce() when the caller needs to check completion.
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
 * @brief Enumerate built-ins followed by SYSTEM and DATA themes in ID order per root
 *
 * @note Returns only the clock on clock-only layouts. Reads manifests and checks asset files
 *       without decoding images. Call outside the display lock.
 * @param[out] out    Owned array on success; release with free()
 * @param[out] count  Number of entries
 * @return
 *       - ESP_OK               List returned
 *       - ESP_ERR_INVALID_ARG  Missing output
 *       - ESP_ERR_NO_MEM       Allocation failed
 *       - Others               Display lock or directory access error
 */
esp_err_t system_ui_list_themes(system_ui_theme_info_t **out, size_t *count);

/**
 * @brief Copy the live theme, including any fallback, rather than the saved preference
 *
 * @param[out] out  Theme identity
 * @return
 *       - ESP_OK                 Theme copied
 *       - ESP_ERR_INVALID_ARG    Missing output
 *       - ESP_ERR_INVALID_STATE  Home unavailable
 *       - Others                 Display lock error
 */
esp_err_t system_ui_current_theme(system_ui_theme_info_t *out);

/** @brief Decoded theme bound to the display session that prepared it. */
typedef struct system_ui_theme_change *system_ui_theme_change_handle_t;

/** @brief Staged UI settings transaction (optional theme change plus language). */
typedef struct system_ui_settings_change *system_ui_settings_change_handle_t;

/**
 * @brief Prepare persistent System UI settings before saving to NVS
 *
 *        Only decodes a theme and checks exclusive display ownership when the effective
 *        theme actually changes; language-only changes require no I/O and work while
 *        an exclusive App owns the display.
 *
 * @param[in]  next  Candidate settings struct (const system_ui_settings_t *)
 * @param[out] out   Owned transaction handle on success, NULL on failure; finish once
 *
 * @return
 *       - ESP_OK                 Prepared
 *       - ESP_ERR_INVALID_ARG    Invalid arguments or theme
 *       - ESP_ERR_INVALID_STATE  Home unavailable or display in use for a theme switch
 *       - Others                 Theme loading or allocation error
 */
esp_err_t system_ui_prepare_settings(const void *next, system_ui_settings_change_handle_t *out);

/**
 * @brief Atomically commit or discard a prepared settings transaction under one display lock
 *
 * @param[in] change  Owned transaction handle, consumed even on error
 * @param[in] apply   False to discard without touching live UI state
 *
 * @return
 *       - ESP_OK                 Committed or discarded
 *       - ESP_ERR_INVALID_ARG    Missing change
 *       - ESP_ERR_INVALID_STATE  Display session changed or unavailable
 *       - Others                 Display lock or renderer error
 */
esp_err_t system_ui_finish_settings(system_ui_settings_change_handle_t change, bool apply);

/**
 * @brief Open or close the home network/QR card
 *
 * @param[in] open  True to open the card, false to close it
 *
 * @return
 *       - ESP_OK                 Updated (or ignored when QR code support is disabled)
 *       - ESP_ERR_INVALID_STATE  System UI is not started
 *       - Others                 Display lock error
 */
esp_err_t system_ui_set_network_card_open(bool open);

/**
 * @brief Decode a theme before persisting its settings, without holding the display lock during I/O
 *
 * @param[in]  theme_id  Built-in or package ID
 * @param[out] out       Owned change on success, NULL on failure; finish exactly once
 *
 * @return
 *       - ESP_OK                 Prepared
 *       - ESP_ERR_INVALID_ARG    Missing output or invalid theme
 *       - ESP_ERR_INVALID_STATE  Home unavailable or display in use
 *       - ESP_ERR_NOT_SUPPORTED  The display only supports the clock
 *       - ESP_ERR_NO_MEM         Allocation failed
 *       - Others                 Display lock, file or decoding error
 */
esp_err_t system_ui_prepare_home_theme(const char *theme_id, system_ui_theme_change_handle_t *out);

/**
 * @brief Apply or discard a prepared theme, consuming the handle even on error
 *
 * @param[in] change  Owned change, must not be NULL
 * @param[in] apply   False to discard without touching the display
 *
 * @return
 *       - ESP_OK                 Applied or discarded
 *       - ESP_ERR_INVALID_ARG    Missing change
 *       - ESP_ERR_INVALID_STATE  Display session changed or unavailable
 *       - Others                 Display lock or renderer error
 */
esp_err_t system_ui_finish_home_theme(system_ui_theme_change_handle_t change, bool apply);

/**
 * @brief Report whether the requested theme fell back during startup or a home rebuild
 *
 * @return
 *       - ESP_OK  No fallback reported
 *       - Others  Theme loading or rendering error
 */
esp_err_t system_ui_home_theme_status(void);

/**
 * @brief Load and apply a home theme without closing the launcher or saving settings
 *
 *        Call from a worker without the display lock. The current theme is retained on failure.
 *
 * @param[in] theme_id  Built-in ID or theme directory name, without a path prefix
 *
 * @return
 *       - ESP_OK                 Applied
 *       - ESP_ERR_INVALID_ARG    Invalid theme ID or manifest
 *       - ESP_ERR_NOT_FOUND      Missing package or image
 *       - ESP_ERR_INVALID_STATE  Home is unavailable or another display owner is active
 *       - ESP_ERR_NOT_SUPPORTED  The display only supports the clock
 *       - ESP_ERR_NO_MEM         Failed to prepare the selected layout
 *       - Others                 File, image, display lock or renderer error
 */
esp_err_t system_ui_set_home_theme(const char *theme_id);

/**
 * @brief Switch the language of built-in UI labels at runtime
 *
 * @param[in] language  New display language
 *
 * @return
 *       - ESP_OK                 Updated
 *       - ESP_ERR_INVALID_ARG    Invalid language enum value
 *       - ESP_ERR_INVALID_STATE  System UI is not started
 *       - Others                 Display lock error
 */
esp_err_t system_ui_set_language(system_ui_language_t language);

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
 * @brief Register launcher integration callbacks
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
 * @brief Trigger a short haptic click feedback pulse if supported by the board
 */
void system_ui_click_feedback(void);

#ifdef __cplusplus
}
#endif
