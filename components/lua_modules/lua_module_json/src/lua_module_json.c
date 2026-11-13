// Lua-facing JSON module; all value conversion lives in the runtime codec.
#include "lua_module_json.h"
#include "cap_lua.h"
#include "claw_lua_value.h"

int luaopen_json(lua_State *L)
{
    return claw_lua_json_open(L);
}

esp_err_t lua_module_json_register(void)
{
    return cap_lua_register_module("json", luaopen_json);
}
