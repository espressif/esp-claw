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
 * @brief Open the "mqtt" Lua module library
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_mqtt(lua_State *L);

/**
 * @brief Register the "mqtt" Lua module and VM exit cleanup handler on a Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from claw_lua_runtime_register_module() or claw_lua_runtime_register_cleanup()
 */
esp_err_t lua_module_mqtt_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Module registry descriptor for "mqtt"
 */
extern const claw_lua_module_desc_t lua_module_mqtt_desc;

#ifdef __cplusplus
}
#endif
