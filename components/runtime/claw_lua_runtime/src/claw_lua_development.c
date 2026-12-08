/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Read-only development queries. All buffers belong to the calling job budget.
#include "claw_lua_internal.h"
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "lauxlib.h"

#define DEVELOPMENT_RESOURCE_MAX 256
#define DEVELOPMENT_INSPECTION_TIMEOUT_US (1000LL * 1000)
#define DEVELOPMENT_MODULES_CODE_BYTES 768
#define DEVELOPMENT_FILE_MT "claw.development.file"

static void development_field(lua_State *L, int table, const char *name)
{
    lua_pushstring(L, name);
    lua_rawget(L, table);
}

static int development_close(lua_State *L)
{
    FILE **file = lua_touserdata(L, 1);
    if (*file) {
        fclose(*file);
        *file = NULL;
    }
    return 0;
}

int claw_lua_runtime_check(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 1);
    development_field(L, 1, "code");
    development_field(L, 1, "path");
    bool code = !lua_isnil(L, 2), path = !lua_isnil(L, 3);
    luaL_argcheck(L, code != path, 1, "supply exactly one of code or path");
    const claw_lua_runtime_config_t *config = claw_lua_runtime_config(claw_lua_runtime_from_state(L));
    size_t length = 0;
    const char *source = NULL, *name = "=lua_check";
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    if (code) {
        luaL_checktype(L, 2, LUA_TSTRING);
        source = lua_tolstring(L, 2, &length);
        if (length > config->max_script_bytes) {
            return claw_lua_module_error(L, "too_large", "script exceeds compile budget");
        }
    } else {
        luaL_checktype(L, 3, LUA_TSTRING);
        const char *file_path = lua_tolstring(L, 3, &length);
        if (strlen(file_path) != length || length >= CLAW_LUA_JOB_PATH_SIZE || !claw_lua_runtime_path_access(L, file_path, false, false)) {
            return claw_lua_module_error(L, "path_denied", "script path is not accessible");
        }
        FILE **guard = lua_newuserdata(L, sizeof(*guard));
        *guard = NULL;
        if (luaL_newmetatable(L, DEVELOPMENT_FILE_MT)) {
            lua_pushcfunction(L, development_close); lua_setfield(L, -2, "__gc");
        }
        lua_setmetatable(L, -2);
        *guard = fopen(file_path, "rb");
        if (!*guard) {
            return claw_lua_module_error(L, "read_failed", "cannot open script");
        }
        long bytes = -1;
        if (!fseek(*guard, 0, SEEK_END)) {
            bytes = ftell(*guard);
        }
        if (bytes < 0 || (size_t)bytes > config->max_script_bytes || fseek(*guard, 0, SEEK_SET)) {
            fclose(*guard); *guard = NULL;
            return claw_lua_module_error(L, "too_large", "cannot read script within compile budget");
        }
        length = (size_t)bytes;
        if (claw_lua_buffer_resize(buffer, length + 1) != ESP_OK) {
            fclose(*guard); *guard = NULL;
            return claw_lua_module_error(L, "no_memory", "compile allocation budget exceeded");
        }
        size_t read = fread(claw_lua_buffer_data(buffer), 1, length, *guard);
        bool ok = read == length && !ferror(*guard);
        if (fclose(*guard)) {
            ok = false;
        }
        *guard = NULL;
        if (!ok) {
            return claw_lua_module_error(L, "read_failed", "cannot read complete script");
        }
        source = claw_lua_buffer_data(buffer);
        name = lua_pushfstring(L, "@%s", file_path);
    }
    int status = luaL_loadbufferx(L, source, length, name, "t");
    claw_lua_buffer_release(buffer);
    if (status != LUA_OK) {
        const char *message = lua_tostring(L, -1);
        lua_pushnil(L);
        lua_createtable(L, 0, 4);
        lua_pushstring(L, status == LUA_ERRSYNTAX ? "syntax_error" : "no_memory"); lua_setfield(L, -2, "code");
        lua_pushstring(L, message ? message : "compilation failed"); lua_setfield(L, -2, "message");
        lua_pushstring(L, path ? lua_tostring(L, 3) : "lua_check"); lua_setfield(L, -2, "path");
        // Lua reports chunk:line:message; paths may contain colons.
        for (const char *p = message; p && (p = strchr(p, ':')); ++p) {
            unsigned line = 0; int consumed = 0;
            if (sscanf(p, ":%u:%n", &line, &consumed) == 1 && consumed > 0 && line <= INT_MAX) {
                lua_pushinteger(L, line); lua_setfield(L, -2, "line"); break;
            }
        }
        return 2;
    }
    lua_pop(L, 1); // Compilation must never execute the loaded closure.
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, true); lua_setfield(L, -2, "valid");
    lua_pushinteger(L, (lua_Integer)length); lua_setfield(L, -2, "bytes");
    lua_pushstring(L, path ? lua_tostring(L, 3) : "lua_check"); lua_setfield(L, -2, "path");
    return 1;
}

bool claw_lua_runtime_job_access(lua_State *L, const char *job_id)
{
    claw_lua_job_snapshot_t snapshot = {0};
    esp_err_t err = claw_lua_runtime_get(claw_lua_runtime_from_state(L), job_id, claw_lua_runtime_context(L), &snapshot);
    claw_lua_runtime_snapshot_free(&snapshot);
    return err == ESP_OK;
}

int claw_lua_runtime_resources(lua_State *L)
{
    const claw_lua_runtime_config_t *config = claw_lua_runtime_config(claw_lua_runtime_from_state(L));
    const char *resource = lua_isnoneornil(L, 1) ? NULL : luaL_checkstring(L, 1);
    if (!config->hw_registry) {
        return claw_lua_module_error(L, "not_supported", "hardware registry is unavailable");
    }
    size_t count = 0;
    esp_err_t err = claw_hw_registry_query(config->hw_registry, resource, NULL, 0, &count);
    if (err == ESP_ERR_NOT_FOUND) {
        return claw_lua_module_error(L, "not_found", "resource is not registered");
    }
    if (err != ESP_OK && err != ESP_ERR_INVALID_SIZE) {
        return claw_lua_module_error(L, "query_failed", esp_err_to_name(err));
    }
    if (count > DEVELOPMENT_RESOURCE_MAX) {
        return claw_lua_module_error(L, "too_large", "hardware query exceeds entry budget");
    }
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    if (claw_lua_buffer_resize(buffer, (count ? count : 1) * sizeof(claw_hw_entry_t)) != ESP_OK) {
        return claw_lua_module_error(L, "no_memory", "hardware query allocation budget exceeded");
    }
    err = claw_hw_registry_query(config->hw_registry, resource, claw_lua_buffer_data(buffer), count, &count);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "busy", "hardware registry changed; query again");
    }
    claw_lua_json_new_array(L);
    const claw_hw_entry_t *entries = claw_lua_buffer_data(buffer);
    for (size_t i = 0; i < count; ++i) {
        const claw_hw_entry_t *entry = &entries[i];
        lua_createtable(L, 0, 6);
        lua_pushstring(L, entry->resource); lua_setfield(L, -2, "resource");
        lua_pushstring(L, entry->owner); lua_setfield(L, -2, "owner");
        lua_pushstring(L, entry->policy == CLAW_HW_SHARED ? "shared" : "exclusive"); lua_setfield(L, -2, "policy");
        lua_pushinteger(L, entry->users); lua_setfield(L, -2, "users");
        lua_pushboolean(L, !entry->users || entry->policy == CLAW_HW_SHARED); lua_setfield(L, -2, "available");
        if (!strncmp(entry->owner, "lua/job/", 8)) {
            lua_pushstring(L, entry->owner + 8);
            lua_setfield(L, -2, "job_id");
        }
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    claw_lua_buffer_release(buffer);
    return 1;
}

/* Limits are host configuration, so the fixed query embeds them instead of exposing a Lua API. */
static bool development_modules_code(const claw_lua_runtime_config_t *config, char *code, size_t size)
{
    const struct {
        const char *name;
        uint64_t value;
    } limits[] = {
        {"max_jobs", config->max_jobs}, {"max_concurrent", config->max_concurrent},
        {"max_script_bytes", config->max_script_bytes}, {"max_args_bytes", config->max_args_bytes},
        {"max_vm_bytes", config->max_vm_bytes}, {"max_result_bytes", config->max_result_bytes},
        {"max_inline_result_bytes", config->max_inline_result_bytes}, {"log_bytes", config->log_bytes},
        {"default_timeout_ms", config->default_timeout_ms}, {"max_nested_depth", config->max_nested_depth},
    };
    size_t used = 0;
    int written = snprintf(code, size, "return {modules=require('runtime').modules(),limits={");
    for (size_t i = 0; written >= 0 && (used += (size_t)written) < size && i < sizeof(limits) / sizeof(limits[0]); ++i) {
        // Values beyond the Lua integer range stay exact as decimal strings.
        const char *quote = limits[i].value > (uint64_t)LUA_MAXINTEGER ? "\"" : "";
        written = snprintf(code + used, size - used, "%s=%s%" PRIu64 "%s,", limits[i].name, quote, limits[i].value, quote);
    }
    if (written < 0 || used >= size) {
        return false;
    }
    written = snprintf(code + used, size - used, "}}");
    return written >= 0 && used + (size_t)written < size;
}

// Fixed host queries share the production VM, discovery, path checks and budgets.
// Never accept caller-supplied executable code here (check only compiles it).
esp_err_t claw_lua_runtime_inspect(claw_lua_runtime_handle_t handle, claw_lua_inspect_t query,
                                   const char *args_json, const claw_execution_context_t *context, char **out_json)
{
    if (!handle || !context || !context->principal || !context->principal[0] || !out_json ||
            context->source < CLAW_EXECUTION_MODEL || context->source > CLAW_EXECUTION_MCP ||
            query > CLAW_LUA_INSPECT_DISPLAY || query < CLAW_LUA_INSPECT_MODULES) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_json = NULL;
    const claw_lua_runtime_config_t *config = claw_lua_runtime_config(handle);
    claw_lua_vm_call_t *call = calloc(1, sizeof(*call));
    if (!call) {
        return ESP_ERR_NO_MEM;
    }
    call->runtime = handle;
    call->context = context;
    call->job_id = "inspection";
    call->deadline_us = esp_timer_get_time() + DEVELOPMENT_INSPECTION_TIMEOUT_US;
    call->budget = claw_lua_budget_create(config->max_vm_bytes);
    call->scope = claw_lua_scope_create(claw_lua_runtime_scope_lock(handle), NULL);
    const char *code = "return require('runtime').check(args)";
    char *modules_code = NULL;
    esp_err_t err = ESP_OK;
    if (query == CLAW_LUA_INSPECT_MODULES) {
        modules_code = malloc(DEVELOPMENT_MODULES_CODE_BYTES);
        err = !modules_code ? ESP_ERR_NO_MEM
              : development_modules_code(config, modules_code, DEVELOPMENT_MODULES_CODE_BYTES) ? ESP_OK : ESP_ERR_INVALID_SIZE;
        code = modules_code;
    }
    if (query == CLAW_LUA_INSPECT_DISPLAY) {
        code = "if not package.preload.display then return {state='module_unavailable'} end "
               "return require('display').status()";
    }
    claw_lua_request_t request = {
        .code = code,
        .args_json = args_json ? args_json : "{}",
    };
    if (err == ESP_OK) {
        err = call->budget && call->scope ? claw_lua_runtime_execute_child(call, &request, out_json) : ESP_ERR_NO_MEM;
    }
    free(modules_code);
    claw_lua_scope_release(call->scope);
    claw_lua_budget_release(call->budget);
    free(call);
    return err;
}
