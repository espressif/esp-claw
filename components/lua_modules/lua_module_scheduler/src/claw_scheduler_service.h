/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_scheduler.h"
#include "claw_service_ref.h"
#include "scheduler_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Settings-driven scheduler service handle behind a stable borrowed reference
 *
 *        Lua and CLI borrowers acquire the scheduler through the service reference.
 *        Lifecycle calls (apply_settings, stop, delete) must be serialized by the owner.
 */
typedef struct claw_scheduler_service_t *claw_scheduler_service_handle_t;

/**
 * @brief Scheduler service configuration used to create the underlying scheduler on every enable
 *
 *        Paths are copied during create; callbacks and publish_ctx are borrowed until delete.
 */
typedef claw_scheduler_config_t claw_scheduler_service_config_t;

/**
 * @brief Create a scheduler service in the disabled state with an empty service reference
 *
 * @param[in]  config      Scheduler configuration; schedules_path and publish_event are required
 * @param[out] ret_handle  Created scheduler service handle, NULL on failure
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   config, config->schedules_path, config->publish_event, or ret_handle is NULL
 *       - ESP_ERR_INVALID_SIZE  schedules_path or recovery_schedules_path exceeds internal path buffer
 *       - ESP_ERR_NO_MEM        Out of memory
 */
esp_err_t claw_scheduler_service_create(const claw_scheduler_service_config_t *config,
                                        claw_scheduler_service_handle_t *ret_handle);

/**
 * @brief Apply scheduler settings to enable or disable the underlying scheduler
 *
 *        Enabling creates/restarts the scheduler task and publishes its handle through the reference.
 *        Disabling quiesces borrowers, stops and deletes the scheduler, and clears the reference.
 *
 * @param[in] handle    Scheduler service handle
 * @param[in] settings  Scheduler settings snapshot
 *
 * @return
 *       - ESP_OK               Settings applied
 *       - ESP_ERR_INVALID_ARG  handle or settings is NULL
 *       - Others               Error from claw_service_ref_* or claw_scheduler_*
 */
esp_err_t claw_scheduler_service_apply_settings(claw_scheduler_service_handle_t handle,
                                                const scheduler_settings_t *settings);

/**
 * @brief Get the stable borrowed service reference owned by this scheduler service
 *
 * @param[in] handle  Scheduler service handle, NULL returns NULL
 *
 * @return Borrowed claw_service_ref_handle_t valid until claw_scheduler_service_delete(), or NULL
 */
claw_service_ref_handle_t claw_scheduler_service_get_ref(claw_scheduler_service_handle_t handle);

/**
 * @brief Rebase schedules after a wall-clock time synchronization
 *
 *        No-op returning ESP_OK while the scheduler service is disabled.
 *
 * @param[in] handle  Scheduler service handle
 *
 * @return
 *       - ESP_OK               Schedules rebased, or service is disabled
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_FAIL             One or more schedules failed to recompute next fire time
 */
esp_err_t claw_scheduler_service_handle_time_sync(claw_scheduler_service_handle_t handle);

/**
 * @brief Record a routed scheduler event outcome
 *
 *        No-op returning ESP_OK while the scheduler service is disabled.
 *
 * @param[in] handle    Scheduler service handle
 * @param[in] event_id  Non-empty event ID
 * @param[in] result    Routing outcome code
 *
 * @return
 *       - ESP_OK               Outcome recorded, or service is disabled
 *       - ESP_ERR_INVALID_ARG  handle or event_id is NULL or empty
 *       - ESP_ERR_NOT_FOUND    Unknown or duplicate event_id
 *       - ESP_ERR_NO_MEM       Out of memory persisting state
 *       - Others               Error from claw_scheduler_complete_event()
 */
esp_err_t claw_scheduler_service_complete_event(claw_scheduler_service_handle_t handle, const char *event_id,
                                                esp_err_t result);

/**
 * @brief Stop the scheduler worker task and quiesce all reference borrowers
 *
 *        The service reference itself remains valid until claw_scheduler_service_delete().
 *
 * @param[in] handle      Scheduler service handle
 * @param[in] timeout_ms  Total timeout budget for stopping and quiescing, in milliseconds
 *
 * @return
 *       - ESP_OK               Worker stopped and borrowers drained
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_ERR_TIMEOUT      Worker or borrowers did not finish within timeout_ms
 */
esp_err_t claw_scheduler_service_stop(claw_scheduler_service_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Delete a stopped scheduler service and its service reference
 *
 *        Requires claw_scheduler_service_stop() to have succeeded and all borrowers to be gone;
 *        on failure the handle is retained.
 *
 * @param[in] handle  Scheduler service handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Scheduler still running or reference still has active borrowers
 */
esp_err_t claw_scheduler_service_delete(claw_scheduler_service_handle_t handle);

#ifdef __cplusplus
}
#endif
