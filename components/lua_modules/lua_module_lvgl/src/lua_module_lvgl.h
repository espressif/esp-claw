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
 * @brief Open the lvgl Lua module
 *
 * @param[in] L  Lua state
 *
 * @return Number of Lua return values pushed onto the stack (1, the module table)
 */
int luaopen_lvgl(lua_State *L);

/**
 * @brief Register the lvgl module with the Lua runtime without a data root
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from claw_lua_runtime_register_module() or claw_lua_runtime_register_cleanup()
 */
esp_err_t lua_module_lvgl_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Register the lvgl module with an explicit writable data root
 *
 * @param[in] runtime    Lua runtime handle
 * @param[in] data_root  Writable data root path for LVGL filesystem/font access, or NULL to clear
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_SIZE  data_root exceeds the internal path buffer
 *       - Others                Error from claw_lua_runtime_register_module() or claw_lua_runtime_register_cleanup()
 */
esp_err_t lua_module_lvgl_register_with_data_root(claw_lua_runtime_handle_t runtime, const char *data_root);

/**
 * @brief Lua module descriptor for the lvgl module
 *
 *        Installs using the DATA root published through claw_paths.
 */
extern const claw_lua_module_desc_t lua_module_lvgl_desc;

#ifdef __cplusplus
}
#endif
