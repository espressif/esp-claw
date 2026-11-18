/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Shutdown coordinator: admission leases and one retained
// cleanup worker. It does not register or dispatch business operations.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct claw_lifecycle_t *claw_lifecycle_handle_t;
typedef struct {
    esp_err_t (*drain)(void *ctx, int64_t deadline_us);
    void *ctx;
} claw_lifecycle_config_t;
esp_err_t claw_lifecycle_create(const claw_lifecycle_config_t *config, claw_lifecycle_handle_t *out);
esp_err_t claw_lifecycle_open(claw_lifecycle_handle_t handle);
bool claw_lifecycle_acquire(claw_lifecycle_handle_t handle);
void claw_lifecycle_release(claw_lifecycle_handle_t handle);
// Close admission immediately; the worker waits for existing leases before
// drain(). A timeout retains the worker and every dependency for a later retry.
esp_err_t claw_lifecycle_stop(claw_lifecycle_handle_t handle, uint32_t timeout_ms);
uint32_t claw_lifecycle_remaining_ms(int64_t deadline_us);
// Caller must also quiesce lifecycle API users. Requires closed and drained.
esp_err_t claw_lifecycle_delete(claw_lifecycle_handle_t handle);
