/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_web_search.h"
#include "lua_http_client.h"
#include "claw_lua_value.h"
#include <stdlib.h>
#include <string.h>
#include "lauxlib.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define WEB_SEARCH_RESULT_COUNT 5
#define WEB_SEARCH_MAX_QUERY_BYTES 1024
#define WEB_SEARCH_MAX_KEY_BYTES 320
#define WEB_SEARCH_DEFAULT_RESPONSE_BYTES (64 * 1024)
#define WEB_SEARCH_MAX_RESPONSE_BYTES (256 * 1024)

typedef enum { SEARCH_BRAVE, SEARCH_TAVILY, SEARCH_BOCHA } search_provider_t;
typedef struct {
    search_provider_t provider;
    char key[WEB_SEARCH_MAX_KEY_BYTES];
} search_config_t;
struct lua_search_module_t {
    SemaphoreHandle_t mutex;
    search_config_t current;
};

static int search_decode(lua_State *L)
{
    size_t length;
    const char *text = luaL_checklstring(L, 1, &length);
    claw_lua_json_decode(L, text, length);
    return 1;
}

static void search_field(lua_State *L, int source, int target, const char *from, const char *to, const char *fallback)
{
    lua_getfield(L, source, from);
    if (fallback && (lua_type(L, -1) != LUA_TSTRING || !lua_rawlen(L, -1))) {
        lua_pop(L, 1); lua_getfield(L, source, fallback);
    }
    if (lua_type(L, -1) != LUA_TSTRING) {
        lua_pop(L, 1);
        lua_pushliteral(L, "");
    }
    lua_setfield(L, target, to);
}

static int search_run(lua_State *L)
{
    lua_search_module_handle_t module = claw_lua_module_context(L, "web_search");
    search_config_t *config = lua_newuserdatauv(L, sizeof(*config), 0);
    xSemaphoreTake(module->mutex, portMAX_DELAY);
    *config = module->current;
    xSemaphoreGive(module->mutex);
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushliteral(L, "query"); lua_rawget(L, 1);
    size_t query_length;
    const char *query = luaL_checklstring(L, -1, &query_length);
    luaL_argcheck(L, query_length && query_length <= WEB_SEARCH_MAX_QUERY_BYTES && strlen(query) == query_length, 1, "query must be 1..1024 bytes without NUL");
    int query_index = lua_gettop(L);
    lua_getfield(L, 1, "max_response_bytes");
    lua_Integer maximum = lua_isnil(L, -1) ? WEB_SEARCH_DEFAULT_RESPONSE_BYTES : luaL_checkinteger(L, -1);
    luaL_argcheck(L, maximum > 0 && maximum <= WEB_SEARCH_MAX_RESPONSE_BYTES, 1, "max_response_bytes must be 1..262144");
    lua_pop(L, 1);
    // Invalid arguments raise before configuration is considered.
    if (!config->key[0]) {
        return claw_lua_module_error(L, "not_configured", "selected search provider has no API key");
    }
    lua_createtable(L, 0, 5);
    int request = lua_gettop(L);
    lua_pushinteger(L, maximum); lua_setfield(L, request, "max_bytes");
    lua_createtable(L, 0, 3);
    int headers = lua_gettop(L);
    lua_pushliteral(L, "application/json"); lua_setfield(L, headers, "Accept");
    const char *policy;
    if (config->provider == SEARCH_BRAVE) {
        policy = "api.search.brave.com";
        lua_pushstring(L, config->key); lua_setfield(L, headers, "X-Subscription-Token");
        char *encoded = lua_newuserdatauv(L, query_length * 3 + 1, 0);
        static const char hex[] = "0123456789ABCDEF";
        size_t used = 0;
        for (size_t i = 0; i < query_length; ++i) {
            unsigned char c = query[i];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-_.~", c)) {
                encoded[used++] = (char)c;
            } else {
                encoded[used++] = '%';
                encoded[used++] = hex[c >> 4];
                encoded[used++] = hex[c & 15];
            }
        }
        encoded[used] = '\0';
        lua_pushfstring(L, "https://api.search.brave.com/res/v1/web/search?q=%s&count=%d", encoded, WEB_SEARCH_RESULT_COUNT);
        lua_setfield(L, request, "url"); lua_pop(L, 1);
    } else {
        bool bocha = config->provider == SEARCH_BOCHA;
        policy = bocha ? "api.bochaai.com" : "api.tavily.com";
        lua_pushstring(L, bocha ? "https://api.bochaai.com/v1/web-search" : "https://api.tavily.com/search"); lua_setfield(L, request, "url");
        lua_pushliteral(L, "POST"); lua_setfield(L, request, "method");
        lua_pushliteral(L, "application/json"); lua_setfield(L, headers, "Content-Type");
        lua_pushfstring(L, "Bearer %s", config->key); lua_setfield(L, headers, "Authorization");
        lua_createtable(L, 0, 4);
        lua_pushvalue(L, query_index); lua_setfield(L, -2, "query");
        lua_pushinteger(L, WEB_SEARCH_RESULT_COUNT); lua_setfield(L, -2, bocha ? "count" : "max_results");
        lua_pushboolean(L, bocha); lua_setfield(L, -2, bocha ? "summary" : "include_answer");
        lua_pushstring(L, bocha ? "noLimit" : "basic"); lua_setfield(L, -2, bocha ? "freshness" : "search_depth");
        lua_pushcfunction(L, claw_lua_json_encode); lua_insert(L, -2); lua_call(L, 1, 1);
        lua_setfield(L, request, "body");
    }
    lua_setfield(L, request, "headers");
    int count = lua_http_request_with_policy(L, request, policy, false); // Provider credentials never follow redirects.
    if (count == 2) {
        return 2;
    }
    int response = lua_gettop(L);
    lua_getfield(L, response, "status");
    int status = (int)lua_tointeger(L, -1); lua_pop(L, 1);
    if (status != 200) {
        lua_pushfstring(L, "search provider returned HTTP %d", status);
        return claw_lua_module_error(L, "provider_error", lua_tostring(L, -1));
    }
    lua_pushcfunction(L, search_decode); lua_getfield(L, response, "body");
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        claw_lua_runtime_check_interrupt(L);
        return claw_lua_module_error(L, "invalid_response", lua_tostring(L, -1));
    }
    if (!lua_istable(L, -1)) {
        return claw_lua_module_error(L, "invalid_response", "search response must be an object");
    }
    if (config->provider == SEARCH_BOCHA) {
        lua_getfield(L, -1, "code"); bool ok = lua_tointeger(L, -1) == 200; lua_pop(L, 1);
        if (!ok) {
            return claw_lua_module_error(L, "provider_error", "Bocha search did not succeed");
        }
        lua_getfield(L, -1, "data");
        if (!lua_istable(L, -1)) {
            return claw_lua_module_error(L, "invalid_response", "Bocha response has no data object");
        }
        lua_getfield(L, -1, "webPages");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "value");
        }
    } else if (config->provider == SEARCH_BRAVE) {
        lua_getfield(L, -1, "web");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "results");
        }
    } else {
        lua_getfield(L, -1, "results");
    }
    int results = lua_gettop(L);
    if (!lua_istable(L, results) && !lua_isnil(L, results)) {
        return claw_lua_module_error(L, "invalid_response", "search results must be an array");
    }
    claw_lua_json_new_array(L);
    int output = lua_gettop(L);
    size_t length = lua_istable(L, results) ? lua_rawlen(L, results) : 0;
    if (length > WEB_SEARCH_RESULT_COUNT) {
        length = WEB_SEARCH_RESULT_COUNT;
    }
    for (size_t i = 1; i <= length; ++i) {
        lua_rawgeti(L, results, (lua_Integer)i);
        if (!lua_istable(L, -1)) {
            return claw_lua_module_error(L, "invalid_response", "search result must be an object");
        }
        int item = lua_gettop(L);
        lua_createtable(L, 0, 3);
        int normalized = lua_gettop(L);
        search_field(L, item, normalized, config->provider == SEARCH_BOCHA ? "name" : "title", "title", NULL);
        search_field(L, item, normalized, "url", "url", NULL);
        search_field(L, item, normalized, config->provider == SEARCH_BOCHA ? "summary" : config->provider == SEARCH_TAVILY ? "content" : "description",
                     "description", config->provider == SEARCH_BOCHA ? "snippet" : NULL);
        lua_rawseti(L, output, (lua_Integer)i); lua_pop(L, 1);
    }
    return 1;
}

static int search_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"search", search_run}, {NULL, NULL}};
    luaL_newlib(L, functions);
    return 1;
}

static void search_delete(void *ctx)
{
    lua_search_module_handle_t module = ctx;
    memset(module->current.key, 0, sizeof(module->current.key));
    if (module->mutex) {
        vSemaphoreDelete(module->mutex);
    }
    free(module);
}

esp_err_t lua_module_web_search_configure(lua_search_module_handle_t handle, const lua_module_web_search_config_t *config)
{
    if (!handle || !config || !config->provider || !config->api_key || strlen(config->api_key) >= WEB_SEARCH_MAX_KEY_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    search_provider_t provider;
    if (!strcmp(config->provider, "brave")) {
        provider = SEARCH_BRAVE;
    } else if (!strcmp(config->provider, "bocha")) {
        provider = SEARCH_BOCHA;
    } else if (!strcmp(config->provider, "tavily")) {
        provider = SEARCH_TAVILY;
    } else {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    handle->current.provider = provider;
    memset(handle->current.key, 0, sizeof(handle->current.key));
    strcpy(handle->current.key, config->api_key);
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
}

esp_err_t lua_module_web_search_register(claw_lua_runtime_handle_t runtime, const lua_module_web_search_config_t *config, lua_search_module_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    lua_search_module_handle_t module = calloc(1, sizeof(*module));
    if (!module) {
        return ESP_ERR_NO_MEM;
    }
    module->mutex = xSemaphoreCreateMutex();
    esp_err_t err = module->mutex ? lua_module_web_search_configure(module, config) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = claw_lua_runtime_register_module(runtime, "web_search", search_open, module, search_delete);
    }
    if (err != ESP_OK) {
        search_delete(module);
    } else {
        *out = module;
    }
    return err;
}
