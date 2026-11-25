/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Run the same boundary contracts with the firmware and desktop Lua ABIs.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_lua_value.h"
#include "lauxlib.h"
#include "lualib.h"

typedef struct {
    size_t remaining;
    bool enabled;
} fault_allocator_t;

static void *fault_alloc(void *ctx, void *ptr, size_t old_size, size_t size)
{
    fault_allocator_t *fault = ctx;
    if (!size) {
        free(ptr);
        return NULL;
    }
    if ((!ptr || size > old_size) && fault->enabled) {
        if (!fault->remaining) {
            return NULL;
        }
        --fault->remaining;
    }
    return realloc(ptr, size);
}

static int load_json(lua_State *L)
{
    luaL_requiref(L, "json", claw_lua_json_open, 1);
    return 0;
}

static bool refuse_write(void *ctx, const char *data, size_t length)
{
    (void)ctx; (void)data; (void)length;
    return false;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    lua_State *L = luaL_newstate();
    assert(L);
    luaL_openlibs(L);
    load_json(L);
    claw_lua_value_push_uint64(L, 16777217);
    assert(lua_isinteger(L, -1) && lua_tointeger(L, -1) == 16777217);
    claw_lua_value_push_uint64(L, UINT64_MAX);
    assert(strcmp(lua_tostring(L, -1), "18446744073709551615") == 0);
    lua_pop(L, 2);
    if (luaL_dofile(L, argv[1]) != LUA_OK) {
        fprintf(stderr, "%s\n", lua_tostring(L, -1));
        return 1;
    }
    lua_pushliteral(L, "result");
    assert(claw_lua_json_write(L, -1, refuse_write, NULL) == CLAW_LUA_VALUE_WRITE);
    lua_close(L);

    // Fail while decoding escaped strings, pushing values and encoding. Closing
    // each VM must release both Lua-owned data and native output buffers.
    for (size_t budget = 0; budget < 160; ++budget) {
        fault_allocator_t fault = {0};
        L = lua_newstate(fault_alloc, &fault, 0);
        assert(L);
        luaL_openlibs(L);
        lua_pushcfunction(L, load_json);
        assert(lua_pcall(L, 0, 0, 0) == LUA_OK);
        assert(luaL_loadstring(L,
                               "local j=require('json'); local v=j.decode([[{\"a\":[1,null,3],\"b\":{\"k\":\"text\\u0000\\ud83d\\ude00\"}}]]); "
                               "return j.encode({v,v,v,v,v})") == LUA_OK);
        fault.enabled = true;
        fault.remaining = budget;
        int status = lua_pcall(L, 0, LUA_MULTRET, 0);
        assert(status == LUA_OK || status == LUA_ERRMEM || status == LUA_ERRRUN);
        fault.enabled = false;
        lua_close(L);
    }
    puts("Lua value contracts and allocation failure cleanup passed");
    return 0;
}
