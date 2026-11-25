/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_service_ref.h"
#include "claw_time_sync.h"
#include "time_sync_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Settings-driven SNTP time synchronization service handle
 *
 *        Owns the underlying claw_time_sync instance behind a stable borrowed service reference.
 *        Lifecycle calls (apply_settings, stop, delete) must be serialized by the owner.
 */
typedef struct claw_time_sync_service_t *claw_time_sync_service_handle_t;

/**
 * @brief Create a time sync service wrapper and its borrowed service reference
 *
 *        The config struct is copied; its callbacks and contexts stay borrowed until
 *        claw_time_sync_service_delete().
 *
 * @param[in]  config      Time sync configuration
 * @param[out] ret_handle  Created service handle, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config or ret_handle is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from claw_service_ref_create()
 */
esp_err_t claw_time_sync_service_create(const claw_time_sync_config_t *config,
                                        claw_time_sync_service_handle_t *ret_handle);

/**
 * @brief Apply time sync enable/disable settings live
 *
 *        Enabling creates or restarts synchronization and publishes the handle through the reference.
 *        Disabling drains reference borrowers, stops and deletes the SNTP owner, and clears the reference.
 *
 * @param[in] handle    Time sync service handle
 * @param[in] settings  Time sync settings struct
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or settings is NULL
 *       - Others               Error from claw_time_sync_*() or claw_service_ref_*()
 */
esp_err_t claw_time_sync_service_apply_settings(claw_time_sync_service_handle_t handle,
                                                const time_sync_settings_t *settings);

/**
 * @brief Get the stable borrowed service reference pointing to the active claw_time_sync handle
 *
 * @param[in] handle  Time sync service handle, may be NULL
 *
 * @return Borrowed service reference handle, or NULL if handle is NULL
 */
claw_service_ref_handle_t claw_time_sync_service_get_ref(claw_time_sync_service_handle_t handle);

/**
 * @brief Stop the sync worker task and drain all reference borrowers within a shared timeout
 *
 *        The service reference stays valid until claw_time_sync_service_delete().
 *
 * @param[in] handle      Time sync service handle
 * @param[in] timeout_ms  Shared timeout budget in milliseconds
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from claw_time_sync_stop() or claw_service_ref_quiesce()
 */
esp_err_t claw_time_sync_service_stop(claw_time_sync_service_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Delete the time sync service, its SNTP owner, and its service reference
 *
 *        Failure retains the handle and any remaining sub-objects for retry.
 *
 * @note Requires claw_time_sync_service_stop() and every reference borrower to be gone before calling.
 *
 * @param[in] handle  Time sync service handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from claw_time_sync_delete() or claw_service_ref_delete()
 */
esp_err_t claw_time_sync_service_delete(claw_time_sync_service_handle_t handle);

#ifdef __cplusplus
}
#endif
