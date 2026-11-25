/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_app.h"
#include "app_registry.h"
#include "claw_paths.h"
#include "claw_lua_value.h"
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
    if (err != ESP_OK) {
        return claw_lua_module_error(L,
                                     err == ESP_ERR_NOT_FOUND ? "app_not_found" : err == ESP_ERR_TIMEOUT || err == CLAW_LUA_ERR_BUSY ? "busy" :
                                     err == ESP_ERR_INVALID_STATE && remove ? "readonly_app" :
                                     err == ESP_ERR_INVALID_ARG ? "invalid_app" : remove ? "remove_failed" : "publish_failed",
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

static int package_revision(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    char revision[APP_PACKAGE_REVISION_SIZE];
    esp_err_t err = app_registry_revision(id, revision);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, err == ESP_ERR_NOT_FOUND ? "not_found" : "revision_failed", esp_err_to_name(err));
    }
    lua_pushstring(L, revision);
    return 1;
}

static const char *store_stage(lua_State *L)
{
    const char *root = claw_paths_get(CLAW_PATH_DATA);
    const char *job = claw_lua_runtime_job_id(L);
    if (!root || !job) {
        return NULL;
    }
    const char *path = lua_pushfstring(L, "%s/cache/app_store/staging/%s", root, job);
    return claw_lua_runtime_path_access(L, path, true, true) ? path : NULL;
}

static int staged_revision(lua_State *L)
{
    const char *stage = store_stage(L);
    if (!stage) {
        return claw_lua_module_error(L, "denied", "staging directory is inaccessible");
    }
    app_package_handle_t package = NULL;
    char revision[APP_PACKAGE_REVISION_SIZE];
    esp_err_t err = app_package_create(&(app_package_config_t) {
        .directory = stage
    }, &package);
    if (err == ESP_OK) {
        err = app_package_revision(package, revision);
    }
    app_package_delete(package);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "revision_failed", esp_err_to_name(err));
    }
    lua_pushstring(L, revision);
    return 1;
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

static int install_staged(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    const char *stage = store_stage(L);
    if (!stage) {
        return claw_lua_module_error(L, "denied", "staging directory is inaccessible");
    }
    app_registry_install_result_t result;
    claw_app_service_handle_t service = claw_lua_module_context(L, "app");
    esp_err_t err = claw_app_service_install(service, &(app_registry_install_config_t) {
        .app_id = id, .source_directory = stage
    }, &result);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "install_failed", esp_err_to_name(err));
    }
    lua_pushstring(L, result.revision);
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
    lua_pushcfunction(L, claw_lua_json_encode);
    lua_pushvalue(L, index);
    lua_call(L, 1, 1);
    return lua_tostring(L, -1);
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

static int package_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"publish", package_publish}, {"remove", package_remove},
        {"install_staged", install_staged}, {"staged_revision", staged_revision}, {"list", list_apps},
        {"revision", package_revision}, {"send_command", send_command},
        {"receive_command", receive_command}, {"reply", reply_command}, {"command_result", command_result}, {NULL, NULL}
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
