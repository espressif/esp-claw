/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_app.h"
#include "app_registry.h"
#include "lauxlib.h"
#include <string.h>

static int package_change(lua_State *L, bool remove)
{
    luaL_checktype(L, 1, LUA_TSTRING);
    size_t length;
    const char *id = luaL_checklstring(L, 1, &length);
    luaL_argcheck(L, length == strlen(id) && app_registry_id_is_valid(id), 1,
                  "id must match [A-Za-z0-9_-] and contain 1..63 bytes");
    // Allocate the success receipt before changing storage. Never replay on delivery failure.
    lua_createtable(L, 0, 1);
    lua_pushvalue(L, 1); lua_setfield(L, -2, "app_id");
    claw_app_service_handle_t service = claw_lua_module_context(L, "app");
    esp_err_t err = remove ? claw_app_service_remove(service, id, NULL) : claw_app_service_publish(service, id);
    if (err != ESP_OK) return claw_lua_module_error(L,
        err == ESP_ERR_NOT_FOUND ? "app_not_found" : err == ESP_ERR_TIMEOUT || err == CLAW_LUA_ERR_BUSY ? "busy" :
        err == ESP_ERR_INVALID_STATE && remove ? "readonly_app" :
        err == ESP_ERR_INVALID_ARG ? "invalid_app" : remove ? "remove_failed" : "publish_failed",
        esp_err_to_name(err));
    return 1;
}

static int package_publish(lua_State *L) { return package_change(L, false); }
static int package_remove(lua_State *L) { return package_change(L, true); }
static int package_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"publish", package_publish}, {"remove", package_remove}, {NULL, NULL}};
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_app_register(claw_lua_runtime_handle_t runtime, claw_app_service_handle_t service)
{
    return claw_lua_runtime_register_module(runtime, "app", package_open, service, NULL);
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_app_register(runtime, ctx);
}
const claw_lua_module_desc_t lua_module_app_desc = {.id = "app", .install = install};
