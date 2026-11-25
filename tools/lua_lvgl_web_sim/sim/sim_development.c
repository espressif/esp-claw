/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Single-session browser compatibility. Firmware uses the real runtime budget/authority.
#include "claw_lua_module.h"
#include "lauxlib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SIM_BUFFER_MAX (4 * 1024 * 1024)
struct claw_lua_buffer_t {
    void *data;
    size_t capacity;
};
void claw_lua_buffer_release(claw_lua_buffer_handle_t handle)
{
    if (handle) {
        free(handle->data);
        handle->data = NULL;
        handle->capacity = 0;
    }
}

static int sim_buffer_gc(lua_State *L)
{
    claw_lua_buffer_release(lua_touserdata(L, 1));
    return 0;
}

claw_lua_buffer_handle_t claw_lua_buffer_new(lua_State *L)
{
    if (luaL_newmetatable(L, "sim.native_buffer")) {
        lua_pushcfunction(L, sim_buffer_gc); lua_setfield(L, -2, "__gc");
    }
    claw_lua_buffer_handle_t handle = lua_newuserdata(L, sizeof(*handle));
    memset(handle, 0, sizeof(*handle)); lua_pushvalue(L, -2); lua_setmetatable(L, -2); lua_remove(L, -2);
    return handle;
}

esp_err_t claw_lua_buffer_resize(claw_lua_buffer_handle_t handle, size_t bytes)
{
    if (!handle || bytes > SIM_BUFFER_MAX) {
        return ESP_ERR_NO_MEM;
    }
    if (!bytes) {
        claw_lua_buffer_release(handle);
        return ESP_OK;
    }
    void *data = realloc(handle->data, bytes);
    if (!data) {
        return ESP_ERR_NO_MEM;
    }
    handle->data = data; handle->capacity = bytes; return ESP_OK;
}

void *claw_lua_buffer_data(claw_lua_buffer_handle_t handle)
{
    return handle->data;
}

size_t claw_lua_buffer_capacity(claw_lua_buffer_handle_t handle)
{
    return handle->capacity;
}

bool claw_lua_runtime_job_access(lua_State *L, const char *job_id)
{
    return job_id && !strcmp(job_id, claw_lua_runtime_job_id(L));
}

bool claw_lua_runtime_path_access(lua_State *L, const char *path, bool write, bool recursive)
{
    (void)L; (void)write; (void)recursive;
    return path && path[0] == '/' && !strstr(path, "..") && !strchr(path, '\\');
}

int claw_lua_module_error(lua_State *L, const char *code, const char *message)
{
    lua_pushnil(L); lua_createtable(L, 0, 2);
    lua_pushstring(L, code); lua_setfield(L, -2, "code");
    lua_pushstring(L, message); lua_setfield(L, -2, "message"); return 2;
}

static int sim_traceback(lua_State *L)
{
    luaL_traceback(L, L, lua_tostring(L, 1), 1);
    return 1;
}

int claw_lua_runtime_pcall(lua_State *L, int nargs, int results)
{
    int index = lua_gettop(L) - nargs;
    lua_pushcfunction(L, sim_traceback); lua_insert(L, index);
    int status = lua_pcall(L, nargs, results, index); lua_remove(L, index); return status;
}

void claw_lua_runtime_log(lua_State *L, const char *operation, const char *message)
{
    (void)L;
    fprintf(stderr, "[native] %.64s: %.2048s\n", operation, message);
}
