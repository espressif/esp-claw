/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Job bindings use structured values; native result buffers are always released.
#include "lua_module_thread.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "claw_lua_value.h"
#include "lauxlib.h"

static int job_error(lua_State *L, esp_err_t err)
{
    lua_pushnil(L);
    lua_newtable(L);
    lua_pushstring(L, err == CLAW_LUA_ERR_BUSY ? "busy" :
                   err == ESP_ERR_NOT_FOUND ? "not_found" : err == ESP_ERR_NO_MEM ? "no_memory" : "invalid_request");
    lua_setfield(L, -2, "code");
    lua_pushstring(L, esp_err_to_name(err)); lua_setfield(L, -2, "message");
    return 2;
}

static const char *job_text(lua_State *L, int index)
{
    luaL_checktype(L, index, LUA_TSTRING);
    size_t length;
    const char *value = luaL_checklstring(L, index, &length);
    luaL_argcheck(L, strlen(value) == length, index, "job text contains a NUL byte");
    return value;
}

static const char *job_string(lua_State *L, int opts, const char *field)
{
    lua_pushstring(L, field); lua_rawget(L, opts);
    const char *value = lua_isnil(L, -1) ? NULL : job_text(L, -1);
    lua_pop(L, 1);
    return value;
}

static void job_request(lua_State *L, claw_lua_request_t *request)
{
    request->path = job_text(L, 1);
    if (!lua_isnoneornil(L, 3)) {
        luaL_checktype(L, 3, LUA_TTABLE);
        lua_getfield(L, 3, "timeout_ms");
        request->timeout_set = !lua_isnil(L, -1);
        if (request->timeout_set) {
            lua_Integer value = luaL_checkinteger(L, -1);
            luaL_argcheck(L, value >= 0, 3, "timeout_ms must be nonnegative");
            request->timeout_ms = (uint32_t)value;
        }
        lua_pop(L, 1);
        request->name = job_string(L, 3, "name");
        request->exclusive = job_string(L, 3, "exclusive");
        lua_getfield(L, 3, "replace");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TBOOLEAN);
        }
        request->replace = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_pushcfunction(L, claw_lua_json_encode); lua_pushvalue(L, 2); lua_call(L, 1, 1);
        request->args_json = lua_tostring(L, -1); // Rooted on this VM's stack until submit copies it.
        luaL_argcheck(L, request->args_json[0] == '{', 2, "args must be an object");
    }
}

static int thread_job_run(lua_State *L)
{
    claw_lua_request_t request = {0};
    job_request(L, &request);
    char *json = NULL;
    esp_err_t err = claw_lua_runtime_run_child(L, &request, &json);
    if (err != ESP_OK) {
        return job_error(L, err);
    }
    claw_lua_json_push_owned(L, json);
    lua_getfield(L, -1, "ok");
    bool ok = lua_toboolean(L, -1); lua_pop(L, 1);
    if (!ok) {
        lua_pushnil(L); lua_getfield(L, -2, "error");
        return 2;
    }
    lua_getfield(L, -1, "value");
    return 1;
}

static int thread_job_start(lua_State *L)
{
    claw_lua_request_t request = {0};
    job_request(L, &request);
    // Allocate the receipt before submission to minimize allocations after acceptance.
    lua_createtable(L, 0, 2);
    lua_pushliteral(L, "accepted"); lua_setfield(L, -2, "status");
    lua_pushliteral(L, "job_id");
    claw_lua_job_id_t id;
    esp_err_t err = lua_module_thread_submit(L, &request, lua_gettop(L) - 1, id);
    if (err != ESP_OK) {
        return job_error(L, err);
    }
    lua_pushstring(L, id); lua_rawset(L, -3);
    return 1;
}

static int thread_job_list(lua_State *L)
{
    const char *status = luaL_optstring(L, 1, NULL);
    char *json = NULL;
    esp_err_t err = claw_lua_runtime_list(claw_lua_runtime_from_state(L), claw_lua_runtime_context(L), &json);
    if (err != ESP_OK) {
        return job_error(L, err);
    }
    claw_lua_json_push_owned(L, json);
    if (!status) {
        return 1;
    }
    int array = lua_gettop(L);
    lua_newtable(L);
    lua_Integer count = 0;
    for (lua_Integer i = 1, n = luaL_len(L, array); i <= n; ++i) {
        lua_rawgeti(L, array, i); lua_getfield(L, -1, "status");
        bool match = !strcmp(lua_tostring(L, -1), status);
        lua_pop(L, 1);
        if (match) {
            lua_rawseti(L, -2, ++count);
        } else {
            lua_pop(L, 1);
        }
    }
    return 1;
}

static int thread_job_get(lua_State *L)
{
    const char *selector = job_text(L, 1);
    claw_lua_job_snapshot_t snapshot;
    esp_err_t err = claw_lua_runtime_get(claw_lua_runtime_from_state(L), claw_lua_job_selector_guess(selector),
                                         selector, claw_lua_runtime_context(L), &snapshot);
    if (err != ESP_OK) {
        return job_error(L, err);
    }
    claw_lua_json_push_owned(L, snapshot.json);
    return 1;
}

static int thread_job_tail(lua_State *L)
{
    const char *selector = job_text(L, 1);
    const char *sequence = luaL_optstring(L, 2, "0");
    char *end = NULL;
    errno = 0;
    uint64_t since = strtoull(sequence, &end, 10);
    luaL_argcheck(L, !errno && sequence[0] && sequence[0] != '-' && end && !*end, 2, "expected unsigned decimal sequence");
    lua_Integer limit = luaL_optinteger(L, 3, 4096);
    luaL_argcheck(L, limit > 0, 3, "max_bytes must be positive");
    char *json = NULL;
    esp_err_t err = claw_lua_runtime_tail(claw_lua_runtime_from_state(L), claw_lua_job_selector_guess(selector),
                                          selector, claw_lua_runtime_context(L), since, (size_t)limit, &json);
    if (err != ESP_OK) {
        return job_error(L, err);
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int thread_job_stop(lua_State *L)
{
    const char *selector = job_text(L, 1);
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    const claw_execution_context_t *ctx = claw_lua_runtime_context(L);
    claw_lua_job_snapshot_t snapshot = {0};
    esp_err_t err = claw_lua_runtime_cancel(runtime, claw_lua_job_selector_guess(selector), selector, ctx, &snapshot);
    if (err != ESP_OK) {
        claw_lua_runtime_snapshot_free(&snapshot);
        return job_error(L, err);
    }
    claw_lua_json_push_owned(L, snapshot.json); // stopping is an acknowledgement, never a completed result.
    return 1;
}

void lua_module_thread_register_job_funcs(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"run", thread_job_run}, {"start", thread_job_start}, {"list", thread_job_list},
        {"get", thread_job_get}, {"tail", thread_job_tail}, {"stop", thread_job_stop}, {NULL, NULL},
    };
    luaL_setfuncs(L, funcs, 0);
}
