/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lua_internal.h"
#include "esp_heap_caps.h"
#include "lauxlib.h"
#include "sdkconfig.h"
#define LUA_BUFFER_MT "claw.native_buffer"
#define MODULE_ERROR_MT "claw.error"

struct claw_lua_buffer_t {
    claw_lua_budget_handle_t budget;
    void *data;
    size_t capacity;
};

void claw_lua_buffer_release(claw_lua_buffer_handle_t handle)
{
    if (!handle || !handle->budget) {
        return;
    }
    claw_lua_budget_resize(handle->budget, handle->data, handle->capacity, 0);
    claw_lua_budget_release(handle->budget);
    handle->budget = NULL; handle->data = NULL; handle->capacity = 0;
}

static int buffer_gc(lua_State *L)
{
    claw_lua_buffer_release(lua_touserdata(L, 1));
    return 0;
}

claw_lua_buffer_handle_t claw_lua_buffer_new(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    if (!call) {
        luaL_error(L, "native buffer requires a managed VM");
    }
    if (luaL_newmetatable(L, LUA_BUFFER_MT)) {
        lua_pushcfunction(L, buffer_gc); lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, buffer_gc); lua_setfield(L, -2, "__close");
    }
    claw_lua_buffer_handle_t handle = lua_newuserdatauv(L, sizeof(*handle), 0);
    *handle = (struct claw_lua_buffer_t) {
        0
    };
    lua_pushvalue(L, -2); lua_setmetatable(L, -2);
    lua_remove(L, -2);
    handle->budget = call->budget;
    claw_lua_budget_retain(handle->budget);
    return handle;
}

esp_err_t claw_lua_buffer_resize(claw_lua_buffer_handle_t handle, size_t capacity)
{
    if (!handle || !handle->budget) {
        return ESP_ERR_INVALID_STATE;
    }
    void *data = claw_lua_budget_resize(handle->budget, handle->data, handle->capacity, capacity);
    if (!data && capacity) {
        return ESP_ERR_NO_MEM;
    }
    handle->data = data; handle->capacity = capacity;
    return ESP_OK;
}

void *claw_lua_buffer_data(claw_lua_buffer_handle_t handle)
{
    return handle->data;
}

claw_lua_buffer_handle_t claw_lua_buffer_check(lua_State *L, int index)
{
    claw_lua_buffer_handle_t buffer = luaL_checkudata(L, index, LUA_BUFFER_MT);
    luaL_argcheck(L, buffer->budget != NULL, index, "buffer is released");
    return buffer;
}

size_t claw_lua_buffer_capacity(claw_lua_buffer_handle_t handle)
{
    return handle->capacity;
}

static void *native_alloc_reserved(size_t bytes, size_t alignment, uint32_t caps)
{
    /* Match IDF's esp_heap_adjust_alignment_to_hw(): PSRAM regions do not carry DMA/cache-align cap bits. */
    uint32_t query_caps = caps;
#ifdef MALLOC_CAP_CACHE_ALIGNED
    query_caps &= ~MALLOC_CAP_CACHE_ALIGNED;
#endif
    if (query_caps & MALLOC_CAP_SPIRAM) {
        query_caps &= ~MALLOC_CAP_DMA;
    }
    size_t free_bytes = heap_caps_get_free_size(query_caps);
    if (free_bytes < bytes || free_bytes - bytes < CONFIG_CLAW_LUA_NATIVE_RESERVE_BYTES) {
        return NULL;
    }
    return heap_caps_aligned_alloc(alignment, bytes, caps);
}

void *claw_lua_alloc_native(lua_State *L, size_t bytes, size_t alignment, uint32_t caps)
{
    if (!L || !bytes) {
        return NULL;
    }
    void *data = native_alloc_reserved(bytes, alignment, caps);
    if (!data) {
        // Unreachable userdata of this VM keep their native buffers until finalized.
        lua_gc(L, LUA_GCCOLLECT);
        data = native_alloc_reserved(bytes, alignment, caps);
    }
    if (data) {
        // The collector only sees the small userdata, so charge it for the native bytes too.
        lua_gc(L, LUA_GCSTEP, bytes);
    }
    return data;
}

static int module_error_tostring(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    bool has_code = lua_getfield(L, 1, "code") == LUA_TSTRING;
    bool has_message = lua_getfield(L, 1, "message") == LUA_TSTRING;
    if (has_code && has_message) {
        lua_pushfstring(L, "%s: %s", lua_tostring(L, -2), lua_tostring(L, -1));
    } else if (has_message) {
        lua_pushvalue(L, -1);
    } else if (has_code) {
        lua_pushvalue(L, -2);
    } else {
        lua_pushliteral(L, "module_error");
    }
    return 1;
}

int claw_lua_module_error(lua_State *L, const char *code, const char *message)
{
    lua_pushnil(L); lua_createtable(L, 0, 2);
    lua_pushstring(L, code); lua_setfield(L, -2, "code");
    lua_pushstring(L, message); lua_setfield(L, -2, "message");
    if (luaL_newmetatable(L, MODULE_ERROR_MT)) {
        lua_pushcfunction(L, module_error_tostring);
        lua_setfield(L, -2, "__tostring");
    }
    lua_setmetatable(L, -2);
    return 2;
}
