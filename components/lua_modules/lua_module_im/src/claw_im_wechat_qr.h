/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_im_gateway.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief WeChat QR login flow handle
 *
 *        Owns the asynchronous QR login worker and state. Credentials are returned via status
 *        queries for explicit host/user persistence and are never auto-saved.
 */
typedef struct claw_im_wechat_qr_t *claw_im_wechat_qr_handle_t;

/**
 * @brief WeChat QR login client configuration
 */
typedef struct {
    const char *base_url, *app_id, *client_version, *route_tag; /*!< Optional API base URL, app ID, client version,
                                                                     and route tag; copied, NULL selects defaults */
} claw_im_wechat_qr_config_t;

/**
 * @brief Snapshot of the current WeChat QR login state and obtained credentials
 */
typedef struct {
    bool active, completed;                                        /*!< True while login is running; true once credentials are ready */
    char session_key[64], status[32], message[160], qr_data_url[256]; /*!< Login session key, state label, status message, and QR URL */
    char account_id[64], user_id[96], token[256], base_url[160];   /*!< Account ID and returned user ID, bot token, and API base URL */
} claw_im_wechat_qr_status_t;

/**
 * @brief Create a WeChat QR login manager
 *
 * @param[in]  config  Client configuration, copied by the object
 * @param[out] out     Created handle, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config or out is NULL, or config strings fail API validation
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from claw_im_wechat_api_create()
 */
esp_err_t claw_im_wechat_qr_create(const claw_im_wechat_qr_config_t *config, claw_im_wechat_qr_handle_t *out);

/**
 * @brief Start or restart an asynchronous WeChat QR login attempt
 *
 *        When force is true, increments the login generation so replies from the previous
 *        generation cannot publish state. When already active and force is false, succeeds as a no-op.
 *
 * @param[in] handle      WeChat QR login handle
 * @param[in] account_id  Optional UTF-8 account label (< 64 bytes); NULL or empty defaults to "default"
 * @param[in] force       True to replace an active login session with a new generation
 *
 * @return
 *       - ESP_OK                 Login started or already active (when force is false)
 *       - ESP_ERR_INVALID_ARG    handle is NULL, or account_id is too long or invalid UTF-8
 *       - ESP_ERR_INVALID_STATE  Lifecycle operation in progress or object is closing
 *       - ESP_ERR_TIMEOUT        Timed out acquiring status mutex
 *       - ESP_ERR_NO_MEM         Failed to spawn the QR login worker task
 */
esp_err_t claw_im_wechat_qr_start_login(claw_im_wechat_qr_handle_t handle, const char *account_id, bool force);

/**
 * @brief Cancel an active WeChat QR login attempt and invalidate its generation
 *
 * @param[in] handle  WeChat QR login handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Lifecycle operation in progress
 *       - ESP_ERR_TIMEOUT        Timed out acquiring status mutex
 */
esp_err_t claw_im_wechat_qr_cancel_login(claw_im_wechat_qr_handle_t handle);

/**
 * @brief Copy the current WeChat QR login status snapshot
 *
 * @param[in]  handle  WeChat QR login handle
 * @param[out] out     Destination status struct
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL
 *       - ESP_ERR_TIMEOUT      Timed out acquiring status mutex
 */
esp_err_t claw_im_wechat_qr_get_status(claw_im_wechat_qr_handle_t handle, claw_im_wechat_qr_status_t *out);

/**
 * @brief Permanently stop the WeChat QR login manager and wait for its worker to exit
 *
 *        Stop is terminal. A timeout retains the owner and worker for a later retry;
 *        deletion requires a successful drain.
 *
 * @param[in] handle      WeChat QR login handle
 * @param[in] timeout_ms  Maximum wait time in milliseconds
 *
 * @return
 *       - ESP_OK                 Stopped and worker exited
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Another lifecycle call is in progress
 *       - ESP_ERR_TIMEOUT        Mutex acquisition or worker exit timed out
 */
esp_err_t claw_im_wechat_qr_stop(claw_im_wechat_qr_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Scrub secrets and delete a stopped WeChat QR login manager
 *
 * @note The host must quiesce external callers and drain via claw_im_wechat_qr_stop() before deleting.
 *
 * @param[in] handle  WeChat QR login handle, NULL is ignored
 *
 * @return
 *       - ESP_OK                 On success, or handle is NULL
 *       - ESP_ERR_INVALID_STATE  Lifecycle call in progress or worker task is still running
 */
esp_err_t claw_im_wechat_qr_delete(claw_im_wechat_qr_handle_t handle);

#ifdef __cplusplus
}
#endif
