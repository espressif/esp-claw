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
 * @brief  Settings-driven scheduler owner behind a stable borrowed reference
 *
 *         Lua and CLI borrowers acquire the scheduler through the reference. Lifecycle calls
 *         (apply_settings/stop/delete) must be serialized by the owner.
 */
typedef struct claw_scheduler_service_t *claw_scheduler_service_handle_t;

/**
 * @brief  Scheduler created on every enable; paths are copied, publish_ctx is borrowed until delete
 */
typedef claw_scheduler_config_t claw_scheduler_service_config_t;

esp_err_t claw_scheduler_service_create(const claw_scheduler_service_config_t *config,
                                        claw_scheduler_service_handle_t *ret_handle);

/**
 * @brief  Enable restarts the scheduler task; disable drains borrowers and deletes the scheduler
 */
esp_err_t claw_scheduler_service_apply_settings(claw_scheduler_service_handle_t handle,
                                                const scheduler_settings_t *settings);

claw_service_ref_handle_t claw_scheduler_service_get_ref(claw_scheduler_service_handle_t handle);

/**
 * @brief  Rebase schedules after a wall-clock change; no-op while disabled
 */
esp_err_t claw_scheduler_service_handle_time_sync(claw_scheduler_service_handle_t handle);

/**
 * @brief  Record a routed scheduler event outcome; no-op while disabled
 */
esp_err_t claw_scheduler_service_complete_event(claw_scheduler_service_handle_t handle, const char *event_id,
                                                esp_err_t result);

/**
 * @brief  Join the scheduler task and drain borrowers; the reference stays valid until delete
 */
esp_err_t claw_scheduler_service_stop(claw_scheduler_service_handle_t handle, uint32_t timeout_ms);

/**
 * @brief  Requires stop and every reference borrower to be gone; failure retains the handle
 */
esp_err_t claw_scheduler_service_delete(claw_scheduler_service_handle_t handle);

#ifdef __cplusplus
}
#endif
