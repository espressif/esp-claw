/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_event_router.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the "event_publisher" Lua module library
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_event_publisher(lua_State *L);

/**
 * @brief Register the "event_publisher" Lua module on a Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 * @param[in] router   Borrowed event router handle used to publish events
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_event_publisher_register(claw_lua_runtime_handle_t runtime, claw_event_router_handle_t router);

/**
 * @brief Module registry descriptor for "event_publisher"
 *
 *        Bind ctx to the claw_event_router_handle_t.
 */
extern const claw_lua_module_desc_t lua_module_event_publisher_desc;

#ifdef __cplusplus
}
#endif
