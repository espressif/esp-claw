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
 * @brief  Settings-driven SNTP owner behind a stable borrowed reference
 *
 *         Lifecycle calls (apply_settings/stop/delete) must be serialized by the owner.
 */
typedef struct claw_time_sync_service_t *claw_time_sync_service_handle_t;

/**
 * @brief  The config is copied; its callbacks and contexts stay borrowed until delete
 */
esp_err_t claw_time_sync_service_create(const claw_time_sync_config_t *config,
                                        claw_time_sync_service_handle_t *ret_handle);

/**
 * @brief  Enable restarts synchronization; disable drains borrowers and deletes the SNTP owner
 */
esp_err_t claw_time_sync_service_apply_settings(claw_time_sync_service_handle_t handle,
                                                const time_sync_settings_t *settings);

claw_service_ref_handle_t claw_time_sync_service_get_ref(claw_time_sync_service_handle_t handle);

/**
 * @brief  Join the sync task and drain borrowers; the reference stays valid until delete
 */
esp_err_t claw_time_sync_service_stop(claw_time_sync_service_handle_t handle, uint32_t timeout_ms);

/**
 * @brief  Requires stop and every reference borrower to be gone; failure retains the handle
 */
esp_err_t claw_time_sync_service_delete(claw_time_sync_service_handle_t handle);

#ifdef __cplusplus
}
#endif
