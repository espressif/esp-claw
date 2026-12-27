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
 * @brief Lua C module loader for the `json` module
 *
 * @param[in,out] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_json(lua_State *L);

/**
 * @brief Register the `json` module with a Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or `json` is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_json_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Static Lua module descriptor for the `json` module
 */
extern const claw_lua_module_desc_t lua_module_json_desc;

#ifdef __cplusplus
}
#endif
