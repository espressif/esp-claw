#include "lua_module_http.h"
#include "lua_http_client.h"
#include <stdlib.h>
#include <string.h>
#include "lauxlib.h"

static int http_request(lua_State *L)
{
    claw_lua_runtime_log(L, "http.request", "begin");
    int count = lua_http_request_with_policy(L, 1, claw_lua_module_context(L, "http"), true);
    claw_lua_runtime_log(L, "http.request", count == 2 && lua_isnil(L, -2) ? "failed" : "completed");
    return count;
}

static int http_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"request", http_request}, {NULL, NULL}};
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_http_register(claw_lua_runtime_handle_t runtime, const char *allowlist_csv)
{
    if (!allowlist_csv) return ESP_ERR_INVALID_ARG;
    char *policy = strdup(allowlist_csv);
    if (!policy) return ESP_ERR_NO_MEM;
    esp_err_t err = claw_lua_runtime_register_module(runtime, "http", http_open, policy, free);
    if (err != ESP_OK) free(policy);
    return err;
}
