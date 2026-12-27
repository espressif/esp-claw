/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_app.h"
#include "app_registry.h"
#include "claw_lua_value.h"
#include "lauxlib.h"
#include <string.h>

#define APP_REMOVE_API "app.remove"
#define APP_ID_BYTES 64

typedef struct {
    const char *id;
    bool readonly;
} readonly_query_t;

static esp_err_t readonly_visit(const app_registry_entry_t *entry, void *user_ctx)
{
    readonly_query_t *query = user_ctx;
    if (!strcmp(entry->app_id, query->id)) {
        query->readonly = entry->manage_mode == APP_REGISTRY_MANAGE_MODE_READONLY;
    }
    return ESP_OK;
}

static int package_error(lua_State *L, esp_err_t err, bool remove)
{
    return claw_lua_module_error(L,
                                 err == ESP_ERR_NOT_FOUND ? "app_not_found" : err == ESP_ERR_TIMEOUT || err == CLAW_LUA_ERR_BUSY ? "busy" :
                                 err == ESP_ERR_INVALID_STATE && remove ? "readonly_app" :
                                 err == ESP_ERR_INVALID_ARG ? "invalid_app" : remove ? "remove_failed" : "publish_failed",
                                 esp_err_to_name(err));
}

static const char *checked_app_id(lua_State *L, int index, bool optional)
{
    if (optional && lua_isnoneornil(L, index)) {
        return NULL;
    }
    luaL_checktype(L, index, LUA_TSTRING);
    size_t length;
    const char *id = luaL_checklstring(L, index, &length);
    luaL_argcheck(L, length == strlen(id) && app_registry_id_is_valid(id), index,
                  "id must match [A-Za-z0-9_-] and contain 1..63 bytes");
    return id;
}

static bool desktop_control_allowed(lua_State *L)
{
    // Running Apps have an IPC instance id and must not launch or stop sibling Apps.
    if (claw_lua_ipc_instance(L) != NULL) {
        return false;
    }
    const claw_execution_context_t *context = claw_lua_runtime_context(L);
    return context && (context->source == CLAW_EXECUTION_MODEL ||
                       context->source == CLAW_EXECUTION_ROUTER ||
                       context->source == CLAW_EXECUTION_CONSOLE);
}

static int package_change(lua_State *L, bool remove)
{
    const char *id = checked_app_id(L, 1, false);
    if (remove) {
        // Reject SYSTEM Apps first so the user is never asked to approve a removal that cannot happen.
        // Unregistered ids still go through removal, which also deletes broken DATA packages.
        readonly_query_t query = {.id = id};
        esp_err_t err = app_registry_foreach(readonly_visit, &query);
        if (err != ESP_OK || query.readonly) {
            return package_error(L, err != ESP_OK ? err : ESP_ERR_INVALID_STATE, remove);
        }
        lua_createtable(L, 0, 1);
        lua_pushstring(L, id); lua_setfield(L, -2, "app_id");
        int denied = claw_lua_runtime_require_approval(L, APP_REMOVE_API);
        if (denied) {
            return denied;
        }
    }
    // Allocate the success receipt before changing storage. Never replay on delivery failure.
    lua_createtable(L, 0, 1);
    lua_pushvalue(L, 1); lua_setfield(L, -2, "app_id");
    claw_app_service_handle_t service = claw_lua_module_context(L, "app");
    esp_err_t err = remove ? claw_app_service_remove(service, id, NULL) : claw_app_service_publish(service, id);
    if (err != ESP_OK) {
        return package_error(L, err, remove);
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

static int list_apps(lua_State *L)
{
    char *json = NULL;
    esp_err_t err = claw_app_service_list(claw_lua_module_context(L, "app"), &json);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "list_failed", esp_err_to_name(err));
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int command_error(lua_State *L, esp_err_t err, const char *missing)
{
    const char *code = "unavailable";
    switch (err) {
    case ESP_ERR_NOT_FOUND: code = missing; break;
    case ESP_ERR_NOT_ALLOWED: code = "denied"; break;
    case ESP_ERR_INVALID_SIZE: code = "too_large"; break;
    case ESP_ERR_INVALID_RESPONSE: code = "wrong_type"; break;
    case ESP_ERR_INVALID_STATE: code = "closed"; break;
    case ESP_ERR_NOT_FINISHED: code = "empty"; break;
    case ESP_ERR_TIMEOUT: code = "timeout"; break;
    case CLAW_LUA_ERR_BUSY: code = "full"; break;
    }
    return claw_lua_module_error(L, code, esp_err_to_name(err));
}

static const char *checked_text(lua_State *L, int index)
{
    size_t size;
    const char *s = luaL_checklstring(L, index, &size);
    luaL_argcheck(L, size && strlen(s) == size, index, "nonempty text required");
    return s;
}

static const char *encode_value(lua_State *L, int index)
{
    index = lua_absindex(L, index);
    lua_pushcfunction(L, claw_lua_json_encode);
    lua_pushvalue(L, index);
    lua_call(L, 1, 1);
    return lua_tostring(L, -1);
}

static int start_app(lua_State *L)
{
    const char *id = checked_app_id(L, 1, false);
    bool replace = true;
    const char *args_json = NULL;
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_getfield(L, 2, "replace");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TBOOLEAN);
            replace = lua_toboolean(L, -1);
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "args");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            // Keep the encoded JSON string on the Lua stack for the service call below.
            args_json = encode_value(L, -1);
        } else {
            lua_pop(L, 1);
        }
    }
    if (!desktop_control_allowed(L)) {
        return claw_lua_module_error(L, "denied", "Desktop App control is not allowed from this context");
    }
    claw_lua_job_id_t job_id;
    esp_err_t err = claw_app_service_start(claw_lua_module_context(L, "app"), id, args_json,
                                           replace ? CLAW_APP_START_REPLACE : CLAW_APP_START_STRICT,
                                           claw_app_service_desktop_context(), job_id);
    if (err != ESP_OK) {
        const char *code = err == ESP_ERR_NOT_FOUND ? "app_not_found"
                           : err == CLAW_LUA_ERR_BUSY || err == ESP_ERR_TIMEOUT ? "busy"
                           : err == ESP_ERR_INVALID_ARG ? "invalid_app"
                           : "start_failed";
        return claw_lua_module_error(L, code, esp_err_to_name(err));
    }
    lua_createtable(L, 0, 3);
    lua_pushstring(L, id); lua_setfield(L, -2, "app_id");
    lua_pushstring(L, job_id); lua_setfield(L, -2, "job_id");
    lua_pushliteral(L, "accepted"); lua_setfield(L, -2, "status");
    return 1;
}

static int stop_app(lua_State *L)
{
    const char *id = checked_app_id(L, 1, true);
    if (!desktop_control_allowed(L)) {
        return claw_lua_module_error(L, "denied", "Desktop App control is not allowed from this context");
    }
    char stopped_id[APP_ID_BYTES];
    esp_err_t err = claw_app_service_stop(claw_lua_module_context(L, "app"), id, claw_app_service_desktop_context(),
                                          stopped_id, sizeof(stopped_id));
    if (err != ESP_OK) {
        const char *code = err == ESP_ERR_NOT_FOUND ? "not_running"
                           : err == ESP_ERR_NOT_ALLOWED ? "denied"
                           : err == ESP_ERR_TIMEOUT ? "busy"
                           : err == ESP_ERR_INVALID_ARG ? "invalid_app"
                           : "stop_failed";
        return claw_lua_module_error(L, code, esp_err_to_name(err));
    }
    lua_createtable(L, 0, 2);
    lua_pushstring(L, stopped_id); lua_setfield(L, -2, "app_id");
    lua_pushliteral(L, "stopping"); lua_setfield(L, -2, "status");
    return 1;
}

static int status_app(lua_State *L)
{
    const char *job_id = checked_text(L, 1);
    if (!desktop_control_allowed(L)) {
        return claw_lua_module_error(L, "denied", "Desktop App control is not allowed from this context");
    }
    char *json = NULL;
    esp_err_t err = claw_app_service_status(claw_lua_module_context(L, "app"), job_id,
                                            claw_app_service_desktop_context(), &json);
    if (err != ESP_OK) {
        const char *code = err == ESP_ERR_NOT_FOUND ? "not_found"
                           : err == ESP_ERR_INVALID_ARG ? "invalid_job"
                           : "status_failed";
        return claw_lua_module_error(L, code, esp_err_to_name(err));
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int send_command(lua_State *L)
{
    const char *app = checked_text(L, 1), *command = checked_text(L, 2);
    bool reply = false;
    if (!lua_isnoneornil(L, 4)) {
        luaL_checktype(L, 4, LUA_TTABLE);
        lua_getfield(L, 4, "reply");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TBOOLEAN);
        }
        reply = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    const char *payload = lua_isnoneornil(L, 3) ? "null" : encode_value(L, 3);
    const claw_app_command_source_t source = {.instance = claw_lua_ipc_instance(L)};
    if (!source.instance) {
        return command_error(L, ESP_ERR_NOT_ALLOWED, "not_running");
    }
    claw_app_command_id_t id;
    lua_createtable(L, 0, 2);
    lua_pushliteral(L, "accepted"); lua_setfield(L, -2, "status");
    esp_err_t err = claw_app_service_send_command(claw_lua_module_context(L, "app"), &source, app, command, payload, reply ? id : NULL);
    if (err != ESP_OK) {
        return command_error(L, err, "not_running");
    }
    if (reply) {
        lua_pushstring(L, id);
        lua_setfield(L, -2, "command_id");
    }
    return 1;
}

static int receive_command(lua_State *L)
{
    claw_lua_ipc_handle_t e = claw_lua_ipc_self(L);
    if (!claw_lua_ipc_ready(e, CLAW_IPC_INBOX)) {
        return command_error(L, ESP_ERR_NOT_FINISHED, "not_found");
    }
    char *packet = lua_newuserdatauv(L, CLAW_APP_COMMAND_BYTES, 0);
    size_t length;
    esp_err_t err = claw_app_service_receive_command(claw_lua_module_context(L, "app"), e, packet, CLAW_APP_COMMAND_BYTES, &length);
    if (err != ESP_OK) {
        return command_error(L, err, "not_found");
    }
    claw_lua_json_decode(L, packet + CLAW_APP_COMMAND_ID_SIZE, length - CLAW_APP_COMMAND_ID_SIZE);
    return 1;
}

static int reply_command(lua_State *L)
{
    const char *id = checked_text(L, 1);
    const char *json = lua_isnoneornil(L, 2) ? "null" : encode_value(L, 2);
    esp_err_t err = claw_app_service_reply(claw_lua_module_context(L, "app"), claw_lua_ipc_instance(L), id, json);
    if (err != ESP_OK) {
        return command_error(L, err, "not_found");
    }
    lua_pushboolean(L, true);
    return 1;
}

static int command_result(lua_State *L)
{
    const char *id = checked_text(L, 1);
    const claw_app_command_source_t source = {.instance = claw_lua_ipc_instance(L), .host = claw_lua_runtime_context(L)};
    char *json = NULL;
    esp_err_t err = claw_app_service_command_result(claw_lua_module_context(L, "app"), &source, id, &json);
    if (err != ESP_OK) {
        return command_error(L, err, "not_found");
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int current_app_id(lua_State *L)
{
    lua_pushstring(L, claw_lua_ipc_app(L));
    return 1;
}

static int package_open(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"id", current_app_id}, {"publish", package_publish}, {"remove", package_remove},
        {"list", list_apps}, {"start", start_app}, {"stop", stop_app}, {"status", status_app},
        {"send_command", send_command}, {"receive_command", receive_command}, {"reply", reply_command},
        {"command_result", command_result}, {NULL, NULL}
    };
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
