/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "esp_err.h"
#include "claw_hw_registry.h"
#include "claw_lua_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct app_cli_t *app_cli_handle_t;

// Borrowed until app_cli_delete.
typedef struct {
    claw_hw_registry_handle_t hardware;
    claw_lua_runtime_handle_t lua;
} app_cli_services_t;

esp_err_t app_cli_create(app_cli_handle_t *ret_handle);
esp_err_t app_cli_start(app_cli_handle_t handle, const app_cli_services_t *services);
// Stop input first; join after cancelling Lua work.
void app_cli_request_stop(app_cli_handle_t handle);
esp_err_t app_cli_join(app_cli_handle_t handle, uint32_t timeout_ms);
esp_err_t app_cli_delete(app_cli_handle_t handle);

#ifdef __cplusplus
}
#endif
