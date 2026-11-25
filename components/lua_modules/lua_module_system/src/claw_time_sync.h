/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Background SNTP time synchronization handle
 *
 *        ESP-IDF SNTP is process-wide, so at most one claw_time_sync instance may exist at a time.
 *        Callbacks and contexts are borrowed until claw_time_sync_delete(). Serialize all lifecycle calls.
 */
typedef struct claw_time_sync_t *claw_time_sync_handle_t;

/**
 * @brief Time synchronization configuration
 */
typedef struct {
    bool (*network_ready)(void *ctx);                        /*!< Optional network readiness probe; NULL assumes network is ready */
    void *network_ready_ctx;                                 /*!< Borrowed user context passed to network_ready */
    void (*on_sync_success)(bool had_valid_time, void *ctx); /*!< Optional callback invoked once valid time is synchronized or observed */
    void *on_sync_success_ctx;                               /*!< Borrowed user context passed to on_sync_success */
    uint32_t disconnected_retry_ms;                          /*!< Retry delay while network is down, in ms (0 selects default 5000; <= INT_MAX) */
    uint32_t sync_retry_ms;                                  /*!< Retry delay after sync failure or completion, in ms (0 selects default 30000; <= INT_MAX) */
    uint32_t max_sync_wait_ms;                               /*!< Maximum wait per SNTP attempt, in ms (0 selects default 45000; <= INT_MAX) */
} claw_time_sync_config_t;

/**
 * @brief Create the singleton SNTP time synchronization object in the stopped state
 *
 * @param[in]  config  Time sync configuration, copied by the object
 * @param[out] out     Created handle, NULL on failure
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config or out is NULL, or any timeout exceeds INT_MAX
 *       - ESP_ERR_INVALID_STATE  Another claw_time_sync instance already owns ESP-IDF SNTP
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_time_sync_create(const claw_time_sync_config_t *config, claw_time_sync_handle_t *out);

/**
 * @brief Start the background SNTP synchronization worker task
 *
 *        Idempotent if already started and not stopping.
 *
 * @param[in] handle  Time sync handle
 *
 * @return
 *       - ESP_OK                 Started or already running
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Stop is already in progress
 *       - ESP_ERR_NO_MEM         Failed to create the worker task
 */
esp_err_t claw_time_sync_start(claw_time_sync_handle_t handle);

/**
 * @brief Request an immediate SNTP synchronization attempt
 *
 *        Concurrent requests coalesce into a single pending synchronization.
 *
 * @param[in] handle  Time sync handle
 *
 * @return
 *       - ESP_OK                 Request queued
 *       - ESP_ERR_INVALID_STATE  handle is NULL, worker is not running, or stop is in progress
 */
esp_err_t claw_time_sync_request(claw_time_sync_handle_t handle);

/**
 * @brief Signal the worker task to stop and wait up to wait_ms for it to exit
 *
 * @param[in] handle   Time sync handle
 * @param[in] wait_ms  Maximum wait time in milliseconds
 *
 * @return
 *       - ESP_OK               Worker stopped
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_ERR_TIMEOUT      Worker did not exit before wait_ms
 */
esp_err_t claw_time_sync_stop(claw_time_sync_handle_t handle, uint32_t wait_ms);

/**
 * @brief Delete a stopped time synchronization object and release SNTP ownership
 *
 * @param[in] handle  Time sync handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Worker is still started or running
 */
esp_err_t claw_time_sync_delete(claw_time_sync_handle_t handle);

/**
 * @brief Check whether the system wall clock is past the minimum valid epoch (2024-01-01 UTC)
 *
 * @return
 *       - true   System time is valid
 *       - false  System time is unset or earlier than 2024-01-01 UTC
 */
bool claw_time_sync_is_valid(void);

#ifdef __cplusplus
}
#endif
