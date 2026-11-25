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
 * @brief Local and Web IM backend handle
 *
 *        Registers the "web" and "local" channels on an IM gateway. Outbound callbacks borrow
 *        the complete gateway message until return.
 */
typedef struct claw_im_local_t *claw_im_local_handle_t;

/**
 * @brief Local/Web IM backend configuration
 */
typedef struct {
    claw_im_gateway_handle_t gateway; /*!< Borrowed until delete; exclusively owns "web" and "local" registrations. Required */
    bool log_messages;                /*!< Log outbound message previews when true */
} claw_im_local_config_t;

/**
 * @brief Create the local/Web IM backend and register "web" and "local" channels
 *
 *        If registration fails partway and rollback unregister fails, *out receives a non-NULL
 *        handle for host cleanup; never free a borrowed backend while in use.
 *
 * @param[in]  config  Backend configuration
 * @param[out] out     Created handle, or retained handle on failed rollback cleanup
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config, config->gateway, or out is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from claw_im_gateway_register_platform() or rollback unregister
 */
esp_err_t claw_im_local_create(const claw_im_local_config_t *config, claw_im_local_handle_t *out);

/**
 * @brief Register or clear the outbound delivery callback for local/Web messages
 *
 *        Setting the identical callback and ctx is idempotent. Replacing a borrowed callback while it is
 *        currently executing returns ESP_ERR_INVALID_STATE; retry after quiescing callers.
 *
 * @param[in] handle    Local IM handle
 * @param[in] callback  Outbound send callback, or NULL to clear (ctx must also be NULL)
 * @param[in] ctx       Borrowed user context passed to callback
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL, or callback is NULL while ctx is non-NULL
 *       - ESP_ERR_INVALID_STATE  A different callback is currently executing
 */
esp_err_t claw_im_local_register_cb(claw_im_local_handle_t handle, claw_im_gateway_send_message_fn callback, void *ctx);

/**
 * @brief Enable "web" and "local" platform admission on the gateway
 *
 *        Idempotent if already started.
 *
 * @param[in] handle  Local IM handle
 *
 * @return
 *       - ESP_OK                 Started or already started
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Not drained or channels are not registered
 *       - Others                 Error from claw_im_gateway_set_platform_enabled()
 */
esp_err_t claw_im_local_start(claw_im_local_handle_t handle);

/**
 * @brief Disable and drain "web" and "local" channels within a shared deadline
 *
 * @param[in] handle      Local IM handle
 * @param[in] timeout_ms  Maximum wait time in milliseconds
 *
 * @return
 *       - ESP_OK               Stopped and drained
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from claw_im_gateway_drain_platform() or claw_im_gateway_set_platform_enabled()
 */
esp_err_t claw_im_local_stop(claw_im_local_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Unregister channels and delete the local/Web IM backend
 *
 *        A failed delete retains the handle for retry.
 *
 * @note Requires a stopped/drained object with host API callers quiesced.
 *
 * @param[in] handle  Local IM handle, NULL is ignored
 *
 * @return
 *       - ESP_OK                 On success, or handle is NULL
 *       - ESP_ERR_INVALID_STATE  Still started, not drained, or callback active
 *       - Others                 Error from claw_im_gateway_unregister_platform()
 */
esp_err_t claw_im_local_delete(claw_im_local_handle_t handle);

#ifdef __cplusplus
}
#endif
