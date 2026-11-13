/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_lua_module.h"
#include "claw_event_router.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

int luaopen_event_publisher(lua_State *L);
esp_err_t lua_module_event_publisher_register(claw_lua_runtime_handle_t runtime, claw_event_router_handle_t router);

#ifdef __cplusplus
}
#endif
