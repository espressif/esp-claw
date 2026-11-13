/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_lua_module.h"

#include "sdkconfig.h"
#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

int luaopen_imu(lua_State *L);
esp_err_t lua_module_imu_register(claw_lua_runtime_handle_t runtime);

#ifdef __cplusplus
}
#endif
