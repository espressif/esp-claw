/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Lua C module loader for the `delay` module
 *
 *        Pushes the module table exposing `delay_ms`, `delay_us`, and `periodic`.
 *
 * @param[in,out] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_delay(lua_State *L);

/**
 * @brief Register the `delay` module with a Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or `delay` is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_delay_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Static Lua module descriptor for the `delay` module
 */
extern const claw_lua_module_desc_t lua_module_delay_desc;

#ifdef __cplusplus
}
#endif
