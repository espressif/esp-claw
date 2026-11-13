/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_thread.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_value.h"
#include "cap_lua.h"
#include "esp_err.h"
#include "lauxlib.h"

#define THREAD_JOB_OUTPUT_SIZE 4096
static char *thread_job_build_args_json(lua_State *L, int index)
{
    if (lua_isnoneornil(L, index)) return NULL;
    luaL_checktype(L, index, LUA_TTABLE);
    lua_pushcfunction(L, claw_lua_json_encode);
    lua_pushvalue(L, index);
    lua_call(L, 1, 1);
    const char *payload = lua_tostring(L, -1);
    if (payload[0] != '{') return (luaL_error(L, "thread: args must encode to an object"), NULL);
    char *copy = strdup(payload);
    lua_pop(L, 1);
    if (!copy) luaL_error(L, "thread: out of memory");
    return copy;
}

static uint32_t thread_job_get_timeout_ms(lua_State *L,
                                                 int opts_idx,
                                                 uint32_t default_value)
{
    lua_Integer value = default_value;

    if (lua_isnoneornil(L, opts_idx)) {
        return default_value;
    }
    if (!lua_istable(L, opts_idx)) {
        luaL_error(L, "thread: opts must be a table or nil");
        return default_value;
    }

    opts_idx = lua_absindex(L, opts_idx);
    lua_getfield(L, opts_idx, "timeout_ms");
    if (!lua_isnil(L, -1)) {
        value = luaL_checkinteger(L, -1);
    }
    lua_pop(L, 1);

    if (value < 0 || (uint64_t)value > UINT32_MAX) {
        luaL_error(L, "thread: opts.timeout_ms must be 0..%u", UINT32_MAX);
    }
    return (uint32_t)value;
}

static bool thread_job_get_bool_field(lua_State *L,
                                             int opts_idx,
                                             const char *field_name,
                                             bool default_value)
{
    bool value = default_value;

    if (lua_isnoneornil(L, opts_idx)) {
        return default_value;
    }
    if (!lua_istable(L, opts_idx)) {
        luaL_error(L, "thread: opts must be a table or nil");
        return default_value;
    }

    opts_idx = lua_absindex(L, opts_idx);
    lua_getfield(L, opts_idx, field_name);
    if (!lua_isnil(L, -1)) {
        if (!lua_isboolean(L, -1)) {
            lua_pop(L, 1);
            luaL_error(L, "thread: opts.%s must be a boolean", field_name);
            return default_value;
        }
        value = lua_toboolean(L, -1);
    }
    lua_pop(L, 1);
    return value;
}

static const char *thread_job_get_string_field(lua_State *L,
                                                      int opts_idx,
                                                      const char *field_name,
                                                      char *buf,
                                                      size_t buf_size)
{
    const char *value = NULL;

    if (buf && buf_size > 0) {
        buf[0] = '\0';
    }
    if (lua_isnoneornil(L, opts_idx)) {
        return NULL;
    }
    if (!lua_istable(L, opts_idx)) {
        luaL_error(L, "thread: opts must be a table or nil");
        return NULL;
    }

    opts_idx = lua_absindex(L, opts_idx);
    lua_getfield(L, opts_idx, field_name);
    if (!lua_isnil(L, -1)) {
        if (!lua_isstring(L, -1)) {
            lua_pop(L, 1);
            luaL_error(L, "thread: opts.%s must be a string", field_name);
            return NULL;
        }
        value = lua_tostring(L, -1);
        if (buf && buf_size > 0) {
            strlcpy(buf, value, buf_size);
            value = buf;
        }
    }
    lua_pop(L, 1);
    return value && value[0] ? value : NULL;
}

static int thread_job_push_result(lua_State *L, esp_err_t err, const char *output)
{
    if (err == ESP_OK) {
        lua_pushboolean(L, true);
        lua_pushstring(L, output ? output : "");
        return 2;
    }

    lua_pushnil(L);
    if (output && output[0]) {
        lua_pushstring(L, output);
    } else {
        lua_pushstring(L, esp_err_to_name(err));
    }
    return 2;
}

static int thread_job_run(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    /* Parse opts (which can raise -> longjmp) before building args_json so a bad
     * opts field cannot leak it. */
    uint32_t timeout_ms = thread_job_get_timeout_ms(L, 3, 0);
    char *args_json = thread_job_build_args_json(L, 2);
    char output[THREAD_JOB_OUTPUT_SIZE] = {0};
    esp_err_t err = cap_lua_run_script(path,
                                       args_json,
                                       timeout_ms,
                                       output,
                                       sizeof(output));

    free(args_json);
    return thread_job_push_result(L, err, output);
}

static int thread_job_start(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    /* Parse opts (which can raise -> longjmp) before building args_json so a bad
     * opts field cannot leak it. */
    uint32_t timeout_ms = thread_job_get_timeout_ms(L, 3, 0);
    char name[64] = {0};
    char exclusive[64] = {0};
    const char *name_value = thread_job_get_string_field(L, 3, "name", name, sizeof(name));
    const char *exclusive_value = thread_job_get_string_field(L, 3, "exclusive", exclusive, sizeof(exclusive));
    bool replace = thread_job_get_bool_field(L, 3, "replace", false);
    char *args_json = thread_job_build_args_json(L, 2);
    char output[THREAD_JOB_OUTPUT_SIZE] = {0};
    esp_err_t err = cap_lua_run_script_async(path,
                                             args_json,
                                             timeout_ms,
                                             name_value,
                                             exclusive_value,
                                             replace,
                                             output,
                                             sizeof(output));

    free(args_json);
    return thread_job_push_result(L, err, output);
}

static int thread_job_list(lua_State *L)
{
    const char *status = luaL_optstring(L, 1, NULL);
    char output[THREAD_JOB_OUTPUT_SIZE] = {0};
    esp_err_t err = cap_lua_list_jobs(status, output, sizeof(output));

    return thread_job_push_result(L, err, output);
}

static int thread_job_get(lua_State *L)
{
    const char *id_or_name = luaL_checkstring(L, 1);
    char output[THREAD_JOB_OUTPUT_SIZE] = {0};
    esp_err_t err = cap_lua_get_job(id_or_name, output, sizeof(output));

    return thread_job_push_result(L, err, output);
}

static int thread_job_stop(lua_State *L)
{
    const char *id_or_name = luaL_checkstring(L, 1);
    lua_Integer wait_value = luaL_optinteger(L, 2, 0);
    char output[THREAD_JOB_OUTPUT_SIZE] = {0};
    esp_err_t err;

    if (wait_value < 0 || (uint64_t)wait_value > UINT32_MAX) {
        return luaL_error(L, "thread.stop: wait_ms must be 0..%u", UINT32_MAX);
    }

    err = cap_lua_stop_job(id_or_name, (uint32_t)wait_value, output, sizeof(output));
    return thread_job_push_result(L, err, output);
}

void lua_module_thread_register_job_funcs(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"run", thread_job_run},
        {"start", thread_job_start},
        {"list", thread_job_list},
        {"get", thread_job_get},
        {"stop", thread_job_stop},
        {NULL, NULL},
    };

    luaL_checktype(L, -1, LUA_TTABLE);
    luaL_setfuncs(L, funcs, 0);
}
