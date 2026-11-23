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

int luaopen_lvgl(lua_State *L);
esp_err_t lua_module_lvgl_register(claw_lua_runtime_handle_t runtime);
esp_err_t lua_module_lvgl_register_with_data_root(claw_lua_runtime_handle_t runtime, const char *data_root);
// Registers with the DATA root published through claw_paths.
extern const claw_lua_module_desc_t lua_module_lvgl_desc;

#ifdef __cplusplus
}
#endif
