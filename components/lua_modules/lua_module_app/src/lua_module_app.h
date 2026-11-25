/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_app_service.h"
#include "claw_lua_module_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the Lua "app" package and command module on a Lua runtime
 *
 * @param[in] runtime  Target Lua runtime handle
 * @param[in] service  Borrowed App service handle passed as module context
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or "app" module is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_app_register(claw_lua_runtime_handle_t runtime, claw_app_service_handle_t service);

/**
 * @brief Module descriptor for the Lua "app" module
 *
 * @note Bind descriptor install ctx to a claw_app_service_handle_t.
 */
extern const claw_lua_module_desc_t lua_module_app_desc;

#ifdef __cplusplus
}
#endif
