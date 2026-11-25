/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"

#include "esp_err.h"
#include "sdkconfig.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_LUA_MODULE_VISION_MOTION_DETECT
/**
 * @brief Open the motion_detect Lua module
 *
 * @param[in] L  Lua state
 *
 * @return Number of Lua return values pushed onto the stack (1, the module table)
 */
int luaopen_motion_detect(lua_State *L);
#endif

#if CONFIG_LUA_MODULE_VISION_COLOR_DETECT
/**
 * @brief Open the esp_vision_core-backed color_detect Lua module
 *
 * @param[in] L  Lua state
 *
 * @return Number of Lua return values pushed onto the stack (1, the module table)
 */
int luaopen_color_detect(lua_State *L);
#endif

#if CONFIG_LUA_MODULE_VISION_QRCODE_DETECT
/**
 * @brief Open the esp_vision_core-backed qrcode_detect Lua module
 *
 * @param[in] L  Lua state
 *
 * @return Number of Lua return values pushed onto the stack (1, the module table)
 */
int luaopen_qrcode_detect(lua_State *L);
#endif

/**
 * @brief Register all enabled vision Lua modules with the Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK          On success, or when no vision submodules are enabled
 *       - ESP_ERR_NO_MEM  Failed to initialize the vision core runtime mutex
 *       - Others          Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_vision_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Lua module descriptor for the vision modules
 */
extern const claw_lua_module_desc_t lua_module_vision_desc;

#ifdef __cplusplus
}
#endif
