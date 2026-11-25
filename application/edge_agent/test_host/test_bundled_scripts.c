/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#include "claw_lua_value.h"
int main(int argc, char **argv)
{
    if (argc != 3) {
        return 2;
    }
    lua_State *L = luaL_newstate();
    if (!L) {
        return 2;
    }
    luaL_openlibs(L);
    luaL_requiref(L, "json", claw_lua_json_open, 0);
    lua_pop(L, 1);
    lua_pushstring(L, argv[2]); lua_setglobal(L, "repo_root");
    int err = luaL_loadfile(L, argv[1]);
    if (!err) {
        err = lua_pcall(L, 0, 0, 0);
    }
    if (err) {
        fprintf(stderr, "%s\n", lua_tostring(L, -1));
    }
    lua_close(L);
    return err ? 1 : 0;
}
