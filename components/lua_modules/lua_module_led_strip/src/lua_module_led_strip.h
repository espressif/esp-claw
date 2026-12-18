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
 * @brief Open the Lua LED strip module
 *
 *        Creates the LED strip metatable and pushes the "led_strip" module table onto the Lua stack.
 *
 * @param[in,out] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1, the module table)
 */
int luaopen_led_strip(lua_State *L);

/**
 * @brief Register the Lua LED strip module with a runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or the "led_strip" module is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_led_strip_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Static module descriptor for the Lua LED strip module
 *
 *        Pass to claw_lua_module_registry_add() during boot-time module installation.
 */
extern const claw_lua_module_desc_t lua_module_led_strip_desc;

#ifdef __cplusplus
}
#endif
