/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Device restart scheduler: at most one delayed restart, drained through prepare() before esp_restart()
 *
 *        All functions except delete may be called concurrently from any task.
 */
typedef struct claw_restart_t *claw_restart_handle_t;

/**
 * @brief Restart scheduler configuration
 */
typedef struct {
    esp_err_t (*prepare)(void *ctx); /*!< Optional graceful shutdown run before the restart; failures are logged only */
    void *ctx;                       /*!< Borrowed prepare context; must outlive the scheduler */
} claw_restart_config_t;

/**
 * @brief Commit callback run by claw_restart_request_committed() under the scheduler lock
 */
typedef esp_err_t (*claw_restart_commit_fn_t)(void *ctx);

/**
 * @brief Create a restart scheduler; its worker task is created on the first request
 *
 * @param[in]  config      Scheduler configuration, copied
 * @param[out] ret_handle  Created scheduler
 *
 * @return
 *       - ESP_OK               Created
 *       - ESP_ERR_INVALID_ARG  config or ret_handle is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_restart_create(const claw_restart_config_t *config, claw_restart_handle_t *ret_handle);

/**
 * @brief Stop the worker and free the scheduler
 *
 * @param[in] handle  Scheduler with no pending restart
 *
 * @return
 *       - ESP_OK                 Deleted
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  A restart is pending or shutting down
 */
esp_err_t claw_restart_delete(claw_restart_handle_t handle);

/**
 * @brief Restart after delay_ms; reason is copied and logged
 *
 * @return
 *       - ESP_OK                 Scheduled
 *       - ESP_ERR_INVALID_ARG    handle or reason is NULL
 *       - ESP_ERR_INVALID_STATE  Another restart is pending or shutting down
 *       - ESP_ERR_NO_MEM         The worker task could not be created; nothing changed
 */
esp_err_t claw_restart_request(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason);

/**
 * @brief Atomically replace any cancellable pending restart with one after delay_ms
 *
 * @return Same as claw_restart_request(); ESP_ERR_INVALID_STATE only when shutdown began or a committed
 *         restart is pending, in which case a restart follows anyway.
 */
esp_err_t claw_restart_replace(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason);

/**
 * @brief Schedule a restart that cannot be cancelled, then run commit
 *
 *        commit persists what the restart applies. It runs under the scheduler lock, so no other request or
 *        cancel interleaves; when it fails nothing stays scheduled and its error is returned.
 *
 * @return Same as claw_restart_request(), or the error from commit
 */
esp_err_t claw_restart_request_committed(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason,
                                         claw_restart_commit_fn_t commit, void *ctx);

/**
 * @brief Cancel the pending restart
 *
 * @return
 *       - ESP_OK                 Cancelled
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_NOT_FOUND      No restart is pending
 *       - ESP_ERR_INVALID_STATE  Shutdown began or the pending restart was committed
 */
esp_err_t claw_restart_cancel(claw_restart_handle_t handle);

#ifdef __cplusplus
}
#endif
