/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_skill.h"
#include "claw_agent.h"
#include "lauxlib.h"
#include <string.h>

static int package_change(lua_State *L, bool remove)
{
    luaL_checktype(L, 1, LUA_TSTRING);
    size_t length;
    const char *id = luaL_checklstring(L, 1, &length);
    luaL_argcheck(L, length == strlen(id) && claw_agent_skill_id_is_valid(id), 1,
                  "id must match [A-Za-z0-9_-] and contain 1..63 bytes");
    // Allocate the success receipt before changing storage. Never replay on delivery failure.
    lua_createtable(L, 0, 1);
    lua_pushvalue(L, 1); lua_setfield(L, -2, "skill_id");
    esp_err_t err = remove ? claw_agent_skill_remove(id) : claw_agent_skill_publish(id);
    if (err != ESP_OK) {
        return claw_lua_module_error(L,
                                     err == ESP_ERR_NOT_FOUND ? "skill_not_found" : err == ESP_ERR_TIMEOUT ? "busy" :
                                     err == ESP_ERR_INVALID_STATE && remove ? "readonly_skill" :
                                     err == ESP_ERR_INVALID_ARG ? "invalid_skill" : remove ? "remove_failed" : "publish_failed",
                                     esp_err_to_name(err));
    }
    return 1;
}

static int package_publish(lua_State *L)
{
    return package_change(L, false);
}

static int package_remove(lua_State *L)
{
    return package_change(L, true);
}

static int package_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"publish", package_publish}, {"remove", package_remove}, {NULL, NULL}};
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_skill_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "skill", package_open, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_skill_desc, "skill", lua_module_skill_register);
