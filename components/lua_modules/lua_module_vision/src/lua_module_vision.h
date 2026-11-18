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

#ifdef __cplusplus
extern "C" {
#endif

#include "lua.h"

#if CONFIG_LUA_MODULE_VISION_MOTION_DETECT
/**
 * @brief Open the motion_detect Lua module.
 *
 * @param L Lua VM state
 *
 * @return Number of Lua return values
 */
int luaopen_motion_detect(lua_State *L);
#endif

#if CONFIG_LUA_MODULE_VISION_COLOR_DETECT
/**
 * @brief Open the esp_vision_core-backed color_detect Lua module.
 *
 * @param L Lua VM state
 *
 * @return Number of Lua return values
 */
int luaopen_color_detect(lua_State *L);
#endif

#if CONFIG_LUA_MODULE_VISION_QRCODE_DETECT
/**
 * @brief Open the esp_vision_core-backed qrcode_detect Lua module.
 *
 * @param L Lua VM state
 *
 * @return Number of Lua return values
 */
int luaopen_qrcode_detect(lua_State *L);
#endif

/**
 * @brief Register all vision Lua modules with Lua runtime.
 *
 * @return ESP_OK on success, or an ESP error code from Lua runtime
 */
esp_err_t lua_module_vision_register(claw_lua_runtime_handle_t runtime);
extern const claw_lua_module_desc_t lua_module_vision_desc;

#ifdef __cplusplus
}
#endif
