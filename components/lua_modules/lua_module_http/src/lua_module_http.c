/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_http.h"
#include "lua_http_client.h"
#include <stdlib.h>
#include <string.h>
#include "lauxlib.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
struct lua_http_module_t {
    SemaphoreHandle_t mutex;
    http_settings_t config;
};
static int http_request(lua_State *L)
{
    claw_lua_runtime_log(L, "http.request", "begin");
    lua_http_module_handle_t module = claw_lua_module_context(L, "http");
    http_settings_t *snapshot = lua_newuserdatauv(L, sizeof(*snapshot), 0);
    xSemaphoreTake(module->mutex, portMAX_DELAY);
    *snapshot = module->config;
    xSemaphoreGive(module->mutex);
    int count = lua_http_request_with_policy(L, 1, snapshot->search_http_allowlist, true);
    claw_lua_runtime_log(L, "http.request", count == 2 && lua_isnil(L, -2) ? "failed" : "completed");
    return count;
}

static int http_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"request", http_request}, {NULL, NULL}};
    luaL_newlib(L, functions);
    return 1;
}

static void http_delete(void *ctx)
{
    lua_http_module_handle_t module = ctx;
    if (module->mutex) {
        vSemaphoreDelete(module->mutex);
    }
    free(module);
}

esp_err_t lua_module_http_configure(lua_http_module_handle_t handle, const char *allowlist)
{
    if (!handle || !allowlist || strlen(allowlist) >= sizeof(handle->config.search_http_allowlist)) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    strcpy(handle->config.search_http_allowlist, allowlist);
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
}

esp_err_t lua_module_http_register(claw_lua_runtime_handle_t runtime, const char *allowlist, lua_http_module_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    lua_http_module_handle_t module = calloc(1, sizeof(*module));
    if (!module) {
        return ESP_ERR_NO_MEM;
    }
    module->mutex = xSemaphoreCreateMutex();
    esp_err_t err = module->mutex ? lua_module_http_configure(module, allowlist) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = claw_lua_runtime_register_module(runtime, "http", http_open, module, http_delete);
    }
    if (err != ESP_OK) {
        http_delete(module);
    } else {
        *out = module;
    }
    return err;
}
