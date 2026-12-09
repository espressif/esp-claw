/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Owned MCP exchanges bridge the SDK protocol into bounded structured Lua values.
#include "lua_module_mcp_client.h"
#include "mcp_transport.h"
#include "claw_http_policy.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_lua_value.h"
#include "esp_mcp_engine.h"
#include "esp_timer.h"
#include "lauxlib.h"
#include "mcp_mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define MCP_REQUEST_METATABLE "claw.mcp.request"
#define MCP_DEFAULT_RESPONSE_BYTES 32768
#define MCP_DISCOVERY_MAX_TIMEOUT_MS 10000
#define MCP_TEXT_MAX_BYTES 1024

struct lua_mcp_client_module_t {
    SemaphoreHandle_t mutex;
    http_settings_t policy;
    atomic_bool busy;
    mcp_mdns_handle_t discovery;
};
typedef struct lua_mcp_client_module_t mcp_module_t;
typedef struct {
    lua_mcp_transport_config_t transport;
    mcp_module_t *module;
    esp_mcp_t *engine;
    esp_mcp_mgr_handle_t manager;
    claw_lua_buffer_handle_t result;
    bool active, seen;
    esp_err_t error;
    int rpc_error;
    size_t result_bytes;
    http_settings_t policy;
    char url[LUA_MCP_MAX_URL_BYTES];
    char endpoint[LUA_MCP_MAX_ENDPOINT_BYTES];
} mcp_request_t;

static void mcp_request_dispose(mcp_request_t *request)
{
    if (request->manager) {
        esp_mcp_mgr_stop(request->manager);
        esp_mcp_mgr_deinit(request->manager);
        request->manager = 0;
    }
    if (request->engine) {
        esp_mcp_destroy(request->engine);
        request->engine = NULL;
    }
    if (request->active) {
        atomic_store(&request->module->busy, false);
        request->active = false;
    }
}

static int mcp_request_gc(lua_State *L)
{
    mcp_request_dispose(lua_touserdata(L, 1));
    return 0;
}

static const char *mcp_option_text(lua_State *L, const char *name, bool required, size_t limit)
{
    lua_pushstring(L, name); lua_rawget(L, 1);
    if (!required && lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return NULL;
    }
    luaL_checktype(L, -1, LUA_TSTRING);
    size_t length;
    const char *text = lua_tolstring(L, -1, &length);
    luaL_argcheck(L, (!required || length) && length < limit && strlen(text) == length, 1, "MCP string is empty, contains NUL or exceeds its limit");
    lua_pop(L, 1);
    return text;
}

static uint32_t mcp_option_integer(lua_State *L, const char *name, uint32_t fallback, uint32_t maximum)
{
    lua_pushstring(L, name); lua_rawget(L, 1);
    lua_Integer value = lua_isnil(L, -1) ? (lua_Integer)fallback : luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    luaL_argcheck(L, value > 0 && (uint64_t)value <= maximum, 1, "MCP numeric option exceeds its limit");
    return (uint32_t)value;
}

static esp_err_t mcp_response(int code, const char *name, const char *json, void *ctx, uint32_t id)
{
    (void)name; (void)id;
    mcp_request_t *request = ctx;
    request->seen = true;
    request->rpc_error = code;
    if (code > 1 || !json) {
        request->error = code > 1 ? code : ESP_ERR_INVALID_RESPONSE;
        return request->error;
    }
    size_t length = strlen(json);
    if (length > request->transport.max_bytes) {
        request->error = ESP_ERR_INVALID_SIZE;
        return request->error;
    }
    if (claw_lua_buffer_capacity(request->result) < length + 1) {
        request->error = claw_lua_buffer_resize(request->result, length + 1);
    }
    if (request->error != ESP_OK) {
        return request->error;
    }
    memcpy(claw_lua_buffer_data(request->result), json, length + 1);
    request->result_bytes = length;
    return ESP_OK;
}

static int mcp_operation(lua_State *L, bool call)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    mcp_module_t *module = claw_lua_module_context(L, "mcp_client");
    const char *base = mcp_option_text(L, "server_url", true, LUA_MCP_MAX_URL_BYTES);
    const char *endpoint = mcp_option_text(L, "endpoint", false, LUA_MCP_MAX_ENDPOINT_BYTES);
    if (!endpoint || !endpoint[0]) {
        endpoint = MCP_MDNS_DEFAULT_ENDPOINT;
    }
    luaL_argcheck(L, !strpbrk(base, "?#") && !strpbrk(endpoint, "?#\\") && !strstr(endpoint, "://"), 1, "server_url and endpoint must not contain queries, fragments or nested URL authorities");
    const char *name = call ? mcp_option_text(L, "tool_name", true, MCP_TEXT_MAX_BYTES) : NULL;
    const char *cursor = call ? NULL : mcp_option_text(L, "cursor", false, MCP_TEXT_MAX_BYTES);
    uint32_t timeout = mcp_option_integer(L, "timeout_ms", LUA_MCP_DEFAULT_TIMEOUT_MS, LUA_MCP_MAX_TIMEOUT_MS);
    size_t maximum = mcp_option_integer(L, "max_response_bytes", MCP_DEFAULT_RESPONSE_BYTES, LUA_MCP_MAX_RESPONSE_BYTES);
    const char *arguments = "{}";
    if (call) {
        lua_pushliteral(L, "arguments"); lua_rawget(L, 1);
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            lua_pushcfunction(L, claw_lua_json_encode); lua_pushvalue(L, -2); lua_call(L, 1, 1);
            size_t bytes;
            arguments = lua_tolstring(L, -1, &bytes);
            luaL_argcheck(L, bytes <= LUA_MCP_MAX_ARGUMENT_BYTES && arguments[0] == '{', 1, "arguments must be an object within 16 KiB");
            cJSON *validated = mcp_protocol_parse_json(arguments, bytes);
            bool valid = cJSON_IsObject(validated);
            cJSON_Delete(validated);
            luaL_argcheck(L, valid, 1, "arguments exceed SDK JSON limits or contain a NUL string");
        }
    }
    mcp_request_t *request = lua_newuserdatauv(L, sizeof(*request), 0);
    memset(request, 0, sizeof(*request));
    if (luaL_newmetatable(L, MCP_REQUEST_METATABLE)) {
        lua_pushcfunction(L, mcp_request_gc); lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, mcp_request_gc); lua_setfield(L, -2, "__close");
    }
    lua_setmetatable(L, -2); lua_toclose(L, lua_gettop(L));
    request->module = module;
    request->transport.L = L;
    request->transport.max_bytes = maximum;
    strlcpy(request->endpoint, endpoint, sizeof(request->endpoint));
    size_t base_length = strlen(base);
    bool slash = base_length && base[base_length - 1] == '/';
    int url_bytes = snprintf(request->url, sizeof(request->url), "%s%s%s", base, slash || endpoint[0] == '/' ? "" : "/",
                             slash && endpoint[0] == '/' ? endpoint + 1 : endpoint);
    luaL_argcheck(L, url_bytes > 0 && (size_t)url_bytes < sizeof(request->url), 1, "MCP endpoint URL exceeds limit");
    xSemaphoreTake(module->mutex, portMAX_DELAY);
    request->policy = module->policy;
    xSemaphoreGive(module->mutex);
    if (!claw_http_url_allowed(request->url, request->policy.search_http_allowlist)) {
        return claw_lua_module_error(L, "host_denied", "MCP URL is outside the configured HTTP host policy");
    }
    request->transport.url = request->url;
    request->transport.endpoint = request->endpoint;
    request->transport.body = claw_lua_buffer_new(L);
    request->transport.frame = claw_lua_buffer_new(L);
    request->result = claw_lua_buffer_new(L);
    timeout = claw_lua_runtime_remaining_ms(L, timeout);
    if (!timeout || claw_lua_runtime_stop_requested(L)) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    request->transport.deadline_us = esp_timer_get_time() + (int64_t)timeout * 1000;
    if (atomic_exchange(&module->busy, true)) {
        return claw_lua_module_error(L, "busy", "Another MCP operation is in progress");
    }
    request->active = true;
    esp_err_t err = esp_mcp_create(&request->engine);
    if (err == ESP_OK) {
        const esp_mcp_mgr_config_t config = {.transport = lua_mcp_transport, .config = &request->transport, .instance = request->engine};
        err = esp_mcp_mgr_init(config, &request->manager);
    }
    if (err == ESP_OK) {
        err = esp_mcp_mgr_start(request->manager);
    }
    if (err == ESP_OK) {
        err = esp_mcp_mgr_register_endpoint(request->manager, request->endpoint, NULL);
    }
    esp_mcp_mgr_req_t operation = {.ep_name = request->endpoint, .cb = mcp_response, .user_ctx = request,
                                   .u.init = {.protocol_version = LUA_MCP_PROTOCOL_VERSION, .name = "esp-claw", .version = "1.0.0", .title = "ESP-Claw"}
                                  };
    if (err == ESP_OK) {
        err = esp_mcp_mgr_post_info_init(request->manager, &operation);
    }
    if (err == ESP_OK && (!request->seen || request->error || request->rpc_error || request->transport.error_code)) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        request->seen = false;
        request->result_bytes = 0;
        if (call) {
            operation.u.call.tool_name = name; operation.u.call.args_json = arguments;
            err = esp_mcp_mgr_post_tools_call(request->manager, &operation);
        } else {
            operation.u.list.cursor = cursor; operation.u.list.limit = -1;
            err = esp_mcp_mgr_post_tools_list(request->manager, &operation);
        }
    }
    mcp_request_dispose(request);
    if (claw_lua_runtime_stop_requested(L)) {
        claw_lua_buffer_release(request->transport.body);
        claw_lua_buffer_release(request->transport.frame);
        claw_lua_buffer_release(request->result);
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    if (request->transport.error_code) {
        return claw_lua_module_error(L, request->transport.error_code, request->transport.error_message);
    }
    if (request->error) {
        return claw_lua_module_error(L, request->error == ESP_ERR_INVALID_SIZE ? "response_too_large" : "mcp_failed", esp_err_to_name(request->error));
    }
    if (request->rpc_error < 0) {
        int count = claw_lua_module_error(L, "protocol_error", claw_lua_buffer_data(request->result));
        lua_pushinteger(L, request->rpc_error); lua_setfield(L, -2, "rpc_code"); return count;
    }
    if (err != ESP_OK || !request->seen || !request->result_bytes) {
        return claw_lua_module_error(L, "mcp_failed", "MCP exchange did not produce a complete result");
    }
    if (request->rpc_error == 1) {
        int count = claw_lua_module_error(L, "remote_error", "Remote MCP tool returned isError=true");
        claw_lua_json_decode(L, claw_lua_buffer_data(request->result), request->result_bytes);
        lua_setfield(L, -2, "result");
        return count;
    }
    claw_lua_json_decode(L, claw_lua_buffer_data(request->result), request->result_bytes);
    return 1;
}

static int mcp_list(lua_State *L)
{
    return mcp_operation(L, false);
}

static int mcp_call(lua_State *L)
{
    return mcp_operation(L, true);
}

static int mcp_discover(lua_State *L)
{
    if (lua_isnoneornil(L, 1)) {
        lua_settop(L, 1);
        lua_newtable(L);
        lua_replace(L, 1);
    }
    luaL_checktype(L, 1, LUA_TTABLE);
    uint32_t timeout = mcp_option_integer(L, "timeout_ms", MCP_MDNS_DEFAULT_TIMEOUT_MS, MCP_DISCOVERY_MAX_TIMEOUT_MS);
    lua_pushliteral(L, "include_self"); lua_rawget(L, 1);
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TBOOLEAN);
    }
    bool include_self = lua_isnil(L, -1) || lua_toboolean(L, -1); lua_pop(L, 1);
    mcp_module_t *module = claw_lua_module_context(L, "mcp_client");
    timeout = claw_lua_runtime_remaining_ms(L, timeout);
    if (!timeout || claw_lua_runtime_stop_requested(L)) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    if (atomic_exchange(&module->busy, true)) {
        return claw_lua_module_error(L, "busy", "Another MCP operation is in progress");
    }
    cJSON *result = NULL;
    esp_err_t err = mcp_mdns_query_devices(module->discovery, timeout, include_self, &result);
    char *json = err == ESP_OK ? cJSON_PrintUnformatted(result) : NULL;
    cJSON_Delete(result);
    atomic_store(&module->busy, false);
    if (claw_lua_runtime_stop_requested(L)) {
        free(json);
        json = NULL;
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    if (!json) {
        return claw_lua_module_error(L, "discovery_failed", esp_err_to_name(err != ESP_OK ? err : ESP_ERR_NO_MEM));
    }
    if (strlen(json) > LUA_MCP_MAX_RESPONSE_BYTES) {
        free(json);
        return claw_lua_module_error(L, "response_too_large", "MCP discovery output exceeds limit");
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int mcp_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"list_tools", mcp_list}, {"call_tool", mcp_call}, {"discover", mcp_discover}, {NULL, NULL}};
    luaL_newlib(L, functions); return 1;
}

static void mcp_module_delete(void *ctx)
{
    mcp_module_t *module = ctx;
    if (module->mutex) {
        vSemaphoreDelete(module->mutex);
    } free(module);
}

esp_err_t lua_module_mcp_client_register(claw_lua_runtime_handle_t runtime, const char *allowlist_csv, mcp_mdns_handle_t discovery, lua_mcp_client_module_handle_t *out)
{
    if (!out || !allowlist_csv || !discovery) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    mcp_module_t *module = calloc(1, sizeof(*module));
    if (!module) {
        return ESP_ERR_NO_MEM;
    }
    module->discovery = discovery;
    module->mutex = xSemaphoreCreateMutex();
    if (!module->mutex || lua_module_mcp_client_configure(module, allowlist_csv) != ESP_OK) {
        mcp_module_delete(module);
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&module->busy, false);
    esp_err_t err = claw_lua_runtime_register_module(runtime, "mcp_client", mcp_open, module, mcp_module_delete);
    if (err != ESP_OK) {
        mcp_module_delete(module);
    } else {
        *out = module;
    }
    return err;
}

esp_err_t lua_module_mcp_client_configure(lua_mcp_client_module_handle_t module, const char *allowlist)
{
    if (!module || !allowlist || strlen(allowlist) >= sizeof(module->policy.search_http_allowlist)) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(module->mutex, portMAX_DELAY);
    strcpy(module->policy.search_http_allowlist, allowlist);
    xSemaphoreGive(module->mutex);
    return ESP_OK;
}
