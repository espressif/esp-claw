/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "llm_inspect_internal.h"
#include "lauxlib.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define INSPECT_GUARD_MT "llm_inspect.result"
#define INSPECT_MAX_PROMPT_BYTES 16384
#define INSPECT_MAX_TIMEOUT_MS 120000U

struct lua_llm_inspect_t {
    SemaphoreHandle_t mutex;
    llm_inspect_runtime_handle_t current;
    llm_inspect_runtime_handle_t active;
};
typedef struct {
    char *text;
    char *error;
    struct llm_inspect_runtime call;
} inspect_result_t;

static int inspect_result_close(lua_State *L)
{
    inspect_result_t *result = lua_touserdata(L, 1);
    free(result->text); free(result->error); result->text = result->error = NULL;
    return 0;
}

static uint32_t inspect_remaining(void *ctx, uint32_t maximum)
{
    return claw_lua_runtime_remaining_ms(ctx, maximum);
}

static int inspect_image(lua_State *L)
{
    lua_llm_inspect_handle_t module = claw_lua_module_context(L, "llm_inspect");
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "path"); luaL_checktype(L, -1, LUA_TSTRING);
    size_t path_size;
    const char *path = lua_tolstring(L, -1, &path_size);
    luaL_argcheck(L, path_size && strlen(path) == path_size, 1, "invalid image path");
    if (!claw_lua_runtime_path_access(L, path, false, false)) {
        return claw_lua_module_error(L, "path_denied", "image must be in permitted storage");
    }
    lua_getfield(L, 1, "prompt"); luaL_checktype(L, -1, LUA_TSTRING);
    size_t prompt_size;
    const char *prompt = lua_tolstring(L, -1, &prompt_size);
    luaL_argcheck(L, prompt_size && prompt_size <= INSPECT_MAX_PROMPT_BYTES && strlen(prompt) == prompt_size, 1, "prompt must be 1..16384 bytes without NUL");
    if (!inspect_remaining(L, INSPECT_MAX_TIMEOUT_MS)) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    if (luaL_newmetatable(L, INSPECT_GUARD_MT)) {
        lua_pushcfunction(L, inspect_result_close); lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, inspect_result_close); lua_setfield(L, -2, "__close");
    }
    inspect_result_t *result = lua_newuserdatauv(L, sizeof(*result), 0);
    memset(result, 0, sizeof(*result));
    lua_pushvalue(L, -2); lua_setmetatable(L, -2); lua_remove(L, -2); lua_toclose(L, -1);
    // Admission is serialized. Immutable configuration can still be replaced while a call runs.
    xSemaphoreTake(module->mutex, portMAX_DELAY);
    llm_inspect_runtime_handle_t runtime = module->current;
    bool busy = module->active != NULL;
    if (runtime && !busy) {
        module->active = runtime;
        result->call = *runtime;
    }
    xSemaphoreGive(module->mutex);
    if (busy) {
        return claw_lua_module_error(L, "busy", "another image inspection is running");
    }
    if (!runtime) {
        return claw_lua_module_error(L, "not_configured", "image inference is not configured");
    }
    result->call.remaining_ms = inspect_remaining; result->call.execution_ctx = L;
    result->call.timeout_ms = inspect_remaining(L, result->call.timeout_ms);
    esp_err_t err = llm_inspect_runtime_infer_image(&result->call, path,
                                                    "Describe visible content plainly. If the image is unclear, state the uncertainty.", prompt,
                                                    &result->text, &result->error);
    xSemaphoreTake(module->mutex, portMAX_DELAY);
    bool obsolete = runtime != module->current;
    module->active = NULL;
    xSemaphoreGive(module->mutex);
    if (obsolete) {
        llm_inspect_runtime_delete(runtime);
    }
    if (claw_lua_runtime_stop_requested(L)) {
        free(result->text); free(result->error);
        result->text = result->error = NULL;
        claw_lua_runtime_check_interrupt(L);
    }
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "inference_failed", result->error ? result->error : esp_err_to_name(err));
    }
    lua_pushstring(L, result->text ? result->text : "");
    return 1;
}

static int inspect_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"inspect_image", inspect_image}, {NULL, NULL}};
    luaL_newlib(L, functions); return 1;
}

static void inspect_delete(void *ctx)
{
    lua_llm_inspect_handle_t module = ctx;
    llm_inspect_runtime_delete(module->current);
    if (module->mutex) {
        vSemaphoreDelete(module->mutex);
    }
    free(module);
}

esp_err_t lua_module_llm_inspect_configure(lua_llm_inspect_handle_t module, const llm_inspect_config_t *config)
{
    if (!module || !config || config->timeout_ms > INT_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    llm_inspect_runtime_handle_t replacement = NULL;
    bool configured = (config->api_key && config->api_key[0]) || (config->backend_type && config->backend_type[0]) ||
                      (config->base_url && config->base_url[0]) || (config->model && config->model[0]);
    if (configured) {
        char *error = NULL;
        esp_err_t err = llm_inspect_runtime_create(config, &replacement, &error);
        free(error);
        if (err != ESP_OK) {
            return err;
        }
    }
    xSemaphoreTake(module->mutex, portMAX_DELAY);
    llm_inspect_runtime_handle_t previous = module->current;
    module->current = replacement;
    bool retained = previous && previous == module->active;
    xSemaphoreGive(module->mutex);
    if (!retained) {
        llm_inspect_runtime_delete(previous);
    }
    return ESP_OK;
}

esp_err_t lua_module_llm_inspect_register(claw_lua_runtime_handle_t runtime, const llm_inspect_config_t *config, lua_llm_inspect_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    lua_llm_inspect_handle_t module = calloc(1, sizeof(*module));
    if (!module) {
        return ESP_ERR_NO_MEM;
    }
    module->mutex = xSemaphoreCreateMutex();
    if (!module->mutex) {
        free(module);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = lua_module_llm_inspect_configure(module, config);
    if (err == ESP_OK) {
        err = claw_lua_runtime_register_module(runtime, "llm_inspect", inspect_open, module, inspect_delete);
    }
    if (err != ESP_OK) {
        inspect_delete(module);
    } else {
        *out = module;
    }
    return err;
}
