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
 * @brief Borrowed native service reference handle
 *
 *        Provides a stable handle that outlives Lua VM and CLI borrowers. The owner quiesces
 *        active leases before stopping, deleting, or replacing the underlying native service.
 */
typedef struct claw_service_ref_t *claw_service_ref_handle_t;

/**
 * @brief Create an empty service reference
 *
 * @param[out] out  Created service reference handle, set to NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  out is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_service_ref_create(claw_service_ref_handle_t *out);

/**
 * @brief Delete a service reference
 *
 *        Requires no active leases; immediately blocks new acquisitions before freeing.
 *
 * @param[in] handle  Service reference handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  One or more leases are still active
 */
esp_err_t claw_service_ref_delete(claw_service_ref_handle_t handle);

/**
 * @brief Acquire a lease on the currently bound native service
 *
 *        Every non-NULL return must be paired with claw_service_ref_release().
 *
 * @param[in] handle  Service reference handle, NULL returns NULL
 *
 * @return Borrowed service pointer, or NULL if handle is NULL, quiesced, or no service is bound
 */
void *claw_service_ref_acquire(claw_service_ref_handle_t handle);

/**
 * @brief Release a lease taken by claw_service_ref_acquire()
 *
 * @param[in] handle  Service reference handle, NULL is ignored
 */
void claw_service_ref_release(claw_service_ref_handle_t handle);

/**
 * @brief Block new acquisitions and wait for all active leases to drain
 *
 * @param[in] handle      Service reference handle
 * @param[in] timeout_ms  Maximum time to wait for active leases to finish, in milliseconds
 *
 * @return
 *       - ESP_OK               All active leases have been released
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_ERR_TIMEOUT      Active leases did not drain within timeout_ms
 */
esp_err_t claw_service_ref_quiesce(claw_service_ref_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Bind or clear the underlying native service pointer and reopen acquisitions
 *
 * @param[in] handle   Service reference handle
 * @param[in] service  Native service pointer to bind, or NULL to clear
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Active leases exist while changing to a different service pointer
 */
esp_err_t claw_service_ref_set(claw_service_ref_handle_t handle, void *service);

#ifdef __cplusplus
}
#endif
