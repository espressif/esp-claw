/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef struct claw_service_ref_t *claw_service_ref_handle_t;
// A stable borrowed reference outlives every Lua VM/CLI borrower. The owner
// quiesces leases before stopping/deleting/replacing its native service.
esp_err_t claw_service_ref_create(claw_service_ref_handle_t *out);
esp_err_t claw_service_ref_delete(claw_service_ref_handle_t handle);
void *claw_service_ref_acquire(claw_service_ref_handle_t handle);
void claw_service_ref_release(claw_service_ref_handle_t handle);
esp_err_t claw_service_ref_quiesce(claw_service_ref_handle_t handle, uint32_t timeout_ms);
esp_err_t claw_service_ref_set(claw_service_ref_handle_t handle, void *service);
