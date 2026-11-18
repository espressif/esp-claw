/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lua_module_ir.h"

#include "claw_lua_module.h"
#include "lua_ir_device.h"
#include "lua_ir_frame.h"
#include "lua_ir_protocol.h"

int luaopen_ir(lua_State *L)
{
    lua_newtable(L);
    lua_ir_device_register(L);
    lua_ir_frame_register(L);
    lua_ir_protocol_register(L);
    return 1;
}

esp_err_t lua_module_ir_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "ir", luaopen_ir, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_ir_desc, "ir", lua_module_ir_register);
