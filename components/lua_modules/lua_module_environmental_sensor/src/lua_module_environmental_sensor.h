/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_lua_module.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

int luaopen_environmental_sensor(lua_State *L);
esp_err_t lua_module_environmental_sensor_register(claw_lua_runtime_handle_t runtime);

#ifdef __cplusplus
}
#endif
