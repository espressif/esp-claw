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

typedef struct claw_time_sync_t *claw_time_sync_handle_t;
typedef struct {
    bool (*network_ready)(void *ctx);
    void *network_ready_ctx;
    void (*on_sync_success)(bool had_valid_time, void *ctx);
    void *on_sync_success_ctx;
    uint32_t disconnected_retry_ms;
    uint32_t sync_retry_ms;
    uint32_t max_sync_wait_ms;
} claw_time_sync_config_t;

// ESP-IDF SNTP is process-wide: at most one service instance may own it.
// Callbacks/configuration are borrowed until delete. Serialize lifecycle calls.
esp_err_t claw_time_sync_create(const claw_time_sync_config_t *config, claw_time_sync_handle_t *out);
esp_err_t claw_time_sync_start(claw_time_sync_handle_t handle);
esp_err_t claw_time_sync_request(claw_time_sync_handle_t handle);
esp_err_t claw_time_sync_stop(claw_time_sync_handle_t handle, uint32_t wait_ms);
esp_err_t claw_time_sync_delete(claw_time_sync_handle_t handle);
bool claw_time_sync_is_valid(void);

#ifdef __cplusplus
}
#endif
