#include "claw_service_ref.h"
/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_lua_module.h"
#include "claw_time_sync.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

int luaopen_system(lua_State *L);
esp_err_t lua_module_system_register_with_time_sync(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t time_sync);
esp_err_t lua_module_system_register(claw_lua_runtime_handle_t runtime);

#ifdef __cplusplus
}
#endif
