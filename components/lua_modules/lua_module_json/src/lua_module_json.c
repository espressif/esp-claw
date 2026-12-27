/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Lua-facing JSON module; all value conversion lives in the runtime codec.
#include "lua_module_json.h"
#include "claw_lua_module.h"
#include "claw_lua_value.h"

int luaopen_json(lua_State *L)
{
    return claw_lua_json_open(L);
}

esp_err_t lua_module_json_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "json", luaopen_json, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_json_desc, "json", lua_module_json_register);
