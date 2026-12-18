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
 * @brief Lua C module loader for the `net` module
 *
 *        Pushes the module table exposing `resolve`, `ping`, `tcp_probe`, and `ifinfo`.
 *
 * @param[in,out] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_net(lua_State *L);

/**
 * @brief Register the `net` module with a Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or `net` is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_net_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Static Lua module descriptor for the `net` module
 */
extern const claw_lua_module_desc_t lua_module_net_desc;

#ifdef __cplusplus
}
#endif
