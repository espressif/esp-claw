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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int luaopen_ble(lua_State *L);
esp_err_t lua_module_ble_register(claw_lua_runtime_handle_t runtime);
extern const claw_lua_module_desc_t lua_module_ble_desc;

#ifdef __cplusplus
}
#endif
