/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_service_ref.h"
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_time_sync.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the "system" Lua module library
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_system(lua_State *L);

/**
 * @brief Register the "system" Lua module with an optional time sync service reference
 *
 * @param[in] runtime    Lua runtime handle
 * @param[in] time_sync  Optional borrowed claw_service_ref_handle_t for time sync; may be NULL
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Out of memory
 *       - Others          Error from esp_timer_create() or claw_lua_runtime_register_module()
 */
esp_err_t lua_module_system_register_with_time_sync(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t time_sync);

/**
 * @brief Register the "system" Lua module without time sync integration
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Out of memory
 *       - Others          Error from esp_timer_create() or claw_lua_runtime_register_module()
 */
esp_err_t lua_module_system_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Module registry descriptor for "system"
 *
 *        Optionally bind ctx to the time sync claw_service_ref_handle_t.
 */
extern const claw_lua_module_desc_t lua_module_system_desc;

#ifdef __cplusplus
}
#endif
