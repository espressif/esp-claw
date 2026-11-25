/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "lua.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the audio Lua module
 *
 * @param[in] L  Lua state
 *
 * @return Number of Lua return values pushed onto the stack (1, the module table)
 */
int luaopen_audio(lua_State *L);

/**
 * @brief Register the audio module with the Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_audio_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Lua module descriptor for the audio module
 */
extern const claw_lua_module_desc_t lua_module_audio_desc;

#ifdef __cplusplus
}
#endif
