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
 * @brief Shutdown coordinator handle
 *
 *        Tracks admission leases and owns one retained cleanup worker. It does not register or dispatch
 *        business operations.
 */
typedef struct claw_lifecycle_t *claw_lifecycle_handle_t;

/**
 * @brief Lifecycle configuration
 */
typedef struct {
    esp_err_t (*drain)(void *ctx, int64_t deadline_us); /*!< Releases owner resources once all leases are gone;
                                                             called from the cleanup worker. Must be reentrant/idempotent
                                                             if a concurrent stop() extends the deadline after timeout. Required */
    void *ctx;                                          /*!< User context passed to drain */
} claw_lifecycle_config_t;

/**
 * @brief Create a lifecycle object in the closed state
 *
 * @param[in]  config  Lifecycle configuration, copied by the object
 * @param[out] out     Created lifecycle handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config, config->drain or out is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_lifecycle_create(const claw_lifecycle_config_t *config, claw_lifecycle_handle_t *out);

/**
 * @brief Claim one-shot initialization and hold a private startup lease
 *
 *        While starting, claw_lifecycle_acquire() stays closed and claw_lifecycle_stop()
 *        prevents publication and waits for claw_lifecycle_release() before calling drain().
 *        Pair every ESP_OK return with claw_lifecycle_release(), even after claw_lifecycle_open().
 *
 * @param[in] handle  Lifecycle handle
 *
 * @return
 *       - ESP_OK                 Startup claimed and leased
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Already starting, open, or stopping
 */
esp_err_t claw_lifecycle_start_acquire(claw_lifecycle_handle_t handle);

/**
 * @brief Open admission so that claw_lifecycle_acquire() can succeed
 *
 * @param[in] handle  Lifecycle handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Already open, or stopped
 */
esp_err_t claw_lifecycle_open(claw_lifecycle_handle_t handle);

/**
 * @brief Take an admission lease
 *
 *        Every successful call must be paired with claw_lifecycle_release().
 *        Startup leases come from claw_lifecycle_start_acquire().
 *
 * @param[in] handle  Lifecycle handle
 *
 * @return
 *       - true   Lease taken
 *       - false  handle is NULL or admission is closed
 */
bool claw_lifecycle_acquire(claw_lifecycle_handle_t handle);

/**
 * @brief Return a lease taken by claw_lifecycle_acquire()
 *
 * @param[in] handle  Lifecycle handle, NULL is ignored
 */
void claw_lifecycle_release(claw_lifecycle_handle_t handle);

/**
 * @brief Close admission and drain the owner
 *
 *        Admission closes immediately; the worker waits for existing leases before calling drain().
 *        A timeout retains the worker and every dependency for a later retry.
 *
 * @note Must not be called from the drain callback.
 *
 * @param[in] handle      Lifecycle handle, NULL is treated as already stopped
 * @param[in] timeout_ms  Time to wait for leases and drain(), in milliseconds
 *
 * @return
 *       - ESP_OK                 Drained, or handle is NULL
 *       - ESP_ERR_INVALID_STATE  Called from the cleanup worker
 *       - ESP_ERR_NO_MEM         Failed to create the cleanup worker
 *       - ESP_ERR_TIMEOUT        Leases or drain() did not finish in time
 *       - Others                 Error returned by drain()
 */
esp_err_t claw_lifecycle_stop(claw_lifecycle_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Get the time left before a deadline
 *
 * @param[in] deadline_us  Absolute deadline in esp_timer_get_time() microseconds
 *
 * @return Remaining milliseconds rounded up, 0 when expired, saturated at UINT32_MAX
 */
uint32_t claw_lifecycle_remaining_ms(int64_t deadline_us);

/**
 * @brief Delete a lifecycle object
 *
 * @note The caller must also quiesce lifecycle API users.
 *
 * @param[in] handle  Lifecycle handle, NULL is ignored
 *
 * @return
 *       - ESP_OK                 On success, or handle is NULL
 *       - ESP_ERR_INVALID_STATE  Still open, leased, or not drained
 */
esp_err_t claw_lifecycle_delete(claw_lifecycle_handle_t handle);

#ifdef __cplusplus
}
#endif
