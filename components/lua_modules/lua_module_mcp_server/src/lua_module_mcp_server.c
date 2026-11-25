/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Lua exposes copied script registration and the host-owned server lifecycle.
#include "lua_module_mcp_server.h"
#include <string.h>
#include "lauxlib.h"

static int server_error(lua_State *L, esp_err_t error)
{
    return claw_lua_module_error(L,
                                 error == ESP_ERR_INVALID_STATE  ? "busy"
                                 : error == ESP_ERR_INVALID_ARG  ? "invalid_export"
                                 : error == ESP_ERR_NO_MEM       ? "no_memory"
                                 : error == ESP_ERR_INVALID_SIZE ? "too_many_exports"
                                 : "mcp_server_failed",
                                 esp_err_to_name(error));
}

static const char *server_text(lua_State *L, const char *field, size_t limit)
{
    lua_pushstring(L, field);
    lua_rawget(L, 1);
    luaL_checktype(L, -1, LUA_TSTRING);
    size_t length;
    const char *text = lua_tolstring(L, -1, &length);
    luaL_argcheck(L, length > 0 && length < limit && strlen(text) == length, 1, "invalid script export string");
    lua_pop(L, 1);
    return text;
}

static bool server_available(lua_State *L)
{
    claw_service_ref_handle_t reference = claw_lua_module_context(L, "mcp_server");
    void *service = claw_service_ref_acquire(reference);
    if (service) {
        claw_service_ref_release(reference);
    }
    return service != NULL;
}

static int server_register_script(lua_State *L)
{
    if (!server_available(L)) {
        return claw_lua_module_error(L, "unavailable", "MCP server is disabled");
    }
    luaL_checktype(L, 1, LUA_TTABLE);
    claw_mcp_script_config_t *config = lua_newuserdatauv(L, sizeof(*config), 0);
    memset(config, 0, sizeof(*config));
    config->name = server_text(L, "name", CLAW_MCP_MAX_NAME);
    config->description = server_text(L, "description", CLAW_MCP_MAX_DESCRIPTION);
    config->path = server_text(L, "path", CLAW_LUA_JOB_PATH_SIZE);
    if (!claw_lua_runtime_path_access(L, config->path, false, false)) {
        return claw_lua_module_error(L, "path_denied", "Script path is outside the permitted storage roots");
    }
    lua_pushliteral(L, "timeout_ms");
    lua_rawget(L, 1);
    lua_Integer timeout = lua_isnil(L, -1) ? 60000 : luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    luaL_argcheck(L, timeout > 0 && timeout <= CLAW_MCP_MAX_TIMEOUT_MS, 1, "timeout_ms must be 1..120000");
    config->timeout_ms = timeout;
    lua_pushliteral(L, "properties");
    lua_rawget(L, 1);
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TTABLE);
        size_t count = lua_rawlen(L, -1);
        luaL_argcheck(L, count <= CLAW_MCP_MAX_PROPERTIES, 1, "at most six string properties are supported");
        size_t entries = 0;
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            luaL_argcheck(L, lua_isinteger(L, -2) && lua_tointeger(L, -2) > 0 && (size_t)lua_tointeger(L, -2) <= count,
                          1, "properties must be a dense array");
            ++entries;
            lua_pop(L, 1);
        }
        luaL_argcheck(L, entries == count, 1, "properties must be a dense array");
        for (size_t i = 0; i < count; ++i) {
            lua_rawgeti(L, -1, i + 1);
            luaL_checktype(L, -1, LUA_TSTRING);
            size_t length;
            const char *name = lua_tolstring(L, -1, &length);
            luaL_argcheck(L, length > 0 && length < CLAW_MCP_MAX_NAME && strlen(name) == length, 1,
                          "invalid property name");
            config->properties[i] = name;
            lua_pop(L, 1);
        }
        config->property_count = count;
    }
    lua_createtable(L, 0, 2);
    lua_pushstring(L, config->name);
    lua_setfield(L, -2, "name");
    lua_pushliteral(L, "registered");
    lua_setfield(L, -2, "status");
    if (claw_lua_runtime_stop_requested(L)) {
        return claw_lua_module_error(L, "cancelled", "Job stopped before registration");
    }
    claw_service_ref_handle_t reference = claw_lua_module_context(L, "mcp_server");
    claw_mcp_server_handle_t service = claw_service_ref_acquire(reference);
    if (!service) {
        return claw_lua_module_error(L, "unavailable", "MCP server is disabled");
    }
    esp_err_t err = claw_mcp_server_register_script(service, config);
    claw_service_ref_release(reference);
    return err == ESP_OK ? 1 : server_error(L, err);
}

static int server_control(lua_State *L, bool start)
{
    const claw_execution_context_t *context = claw_lua_runtime_context(L);
    if (!start && context->source == CLAW_EXECUTION_MCP) {
        return claw_lua_module_error(L, "busy", "An exported MCP script cannot join its own HTTP request");
    }
    lua_createtable(L, 0, 1);
    lua_pushstring(L, start ? "started" : "stopped");
    lua_setfield(L, -2, "status");
    if (claw_lua_runtime_stop_requested(L)) {
        return claw_lua_module_error(L, "cancelled", "Job stopped before server operation");
    }
    claw_service_ref_handle_t reference = claw_lua_module_context(L, "mcp_server");
    claw_mcp_server_handle_t service = claw_service_ref_acquire(reference);
    if (!service) {
        return claw_lua_module_error(L, "unavailable", "MCP server is disabled");
    }
    esp_err_t err = start ? claw_mcp_server_start(service) : claw_mcp_server_stop(service);
    claw_service_ref_release(reference);
    return err == ESP_OK ? 1 : server_error(L, err);
}

static int server_start(lua_State *L)
{
    if (!server_available(L)) {
        return claw_lua_module_error(L, "unavailable", "MCP server is disabled");
    }
    return server_control(L, true);
}

static int server_stop(lua_State *L)
{
    if (!server_available(L)) {
        return claw_lua_module_error(L, "unavailable", "MCP server is disabled");
    }
    return server_control(L, false);
}

static int server_open(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"register_script", server_register_script}, {"start", server_start}, {"stop", server_stop}, {NULL, NULL}
    };
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_mcp_server_register(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t service)
{
    return claw_lua_runtime_register_module(runtime, "mcp_server", server_open, service, NULL);
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_mcp_server_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_mcp_server_desc = {.id = "mcp_server", .install = install};
