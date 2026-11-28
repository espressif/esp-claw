/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_internal.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_system.h"
#include "esp_timer.h"
#include "lauxlib.h"

#define SYSTEM_RESTART_DEFAULT_DELAY_MS 500
#define SYSTEM_RESTART_MIN_DELAY_MS 100
#define SYSTEM_RESTART_MAX_DELAY_MS 60000

typedef struct {
    esp_timer_handle_t restart;
    claw_service_ref_handle_t time_sync;
    lua_module_system_storage_format_cb_t request_storage_format;
    void *storage_format_ctx;
} system_context_t;

void lua_system_push_uint(lua_State *L, uint64_t value)
{
    if (value <= LUA_MAXINTEGER) {
        lua_pushinteger(L, (lua_Integer)value);
    } else {
        char text[24];
        snprintf(text, sizeof(text), "%" PRIu64, value);
        lua_pushstring(L, text);
    }
}

static int system_restart(lua_State *L)
{
    lua_Integer delay = luaL_optinteger(L, 1, SYSTEM_RESTART_DEFAULT_DELAY_MS);
    luaL_argcheck(L, delay >= SYSTEM_RESTART_MIN_DELAY_MS && delay <= SYSTEM_RESTART_MAX_DELAY_MS, 1, "restart delay must be 100..60000 ms");
    system_context_t *context = claw_lua_module_context(L, "system");
    lua_createtable(L, 0, 2);
    lua_pushliteral(L, "accepted"); lua_setfield(L, -2, "status");
    lua_pushinteger(L, delay); lua_setfield(L, -2, "delay_ms");
    if (claw_lua_runtime_stop_requested(L)) {
        return claw_lua_module_error(L, "cancelled", "restart request cancelled");
    }
    esp_err_t err = esp_timer_start_once(context->restart, (uint64_t)delay * 1000);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, err == ESP_ERR_INVALID_STATE ? "busy" : "restart_failed", esp_err_to_name(err));
    }
    return 1;
}

static int system_format_storage(lua_State *L)
{
    system_context_t *context = claw_lua_module_context(L, "system");
    if (!context->request_storage_format) {
        return claw_lua_module_error(L, "unavailable", "storage formatting is not supported");
    }
    /* Reject before persisting so a pending plain restart never silently turns into a format. */
    if (esp_timer_is_active(context->restart)) {
        return claw_lua_module_error(L, "busy", "a restart is already pending");
    }
    lua_createtable(L, 0, 2);
    lua_pushliteral(L, "accepted"); lua_setfield(L, -2, "status");
    lua_pushinteger(L, SYSTEM_RESTART_DEFAULT_DELAY_MS); lua_setfield(L, -2, "delay_ms");
    if (claw_lua_runtime_stop_requested(L)) {
        return claw_lua_module_error(L, "cancelled", "format request cancelled");
    }
    esp_err_t err = context->request_storage_format(context->storage_format_ctx);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "format_failed", esp_err_to_name(err));
    }
    err = esp_timer_start_once(context->restart, (uint64_t)SYSTEM_RESTART_DEFAULT_DELAY_MS * 1000);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "restart_failed", esp_err_to_name(err));
    }
    return 1;
}

static int system_sync_time(lua_State *L)
{
    system_context_t *context = claw_lua_module_context(L, "system");
    if (!context->time_sync) {
        return claw_lua_module_error(L, "unavailable", "time synchronization service is disabled");
    }
    lua_createtable(L, 0, 1); lua_pushliteral(L, "accepted"); lua_setfield(L, -2, "status");
    claw_time_sync_handle_t service = claw_service_ref_acquire(context->time_sync);
    if (!service) {
        return claw_lua_module_error(L, "unavailable", "time synchronization service is disabled");
    }
    esp_err_t err = claw_time_sync_request(service);
    claw_service_ref_release(context->time_sync);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "unavailable", esp_err_to_name(err));
    }
    return 1;
}

void lua_system_add_services(lua_State *L)
{
    lua_pushcfunction(L, system_restart); lua_setfield(L, -2, "restart");
    lua_pushcfunction(L, system_format_storage); lua_setfield(L, -2, "format_storage");
    lua_pushcfunction(L, system_sync_time); lua_setfield(L, -2, "sync_time");
}

static void system_restart_cb(void *ctx)
{
    (void)ctx;
    fflush(NULL);
    esp_restart();
}

static void system_delete(void *ctx)
{
    system_context_t *context = ctx;
    if (context->restart) {
        esp_timer_stop(context->restart);
        esp_timer_delete(context->restart);
    }
    free(context);
}

esp_err_t lua_system_register(claw_lua_runtime_handle_t runtime, const lua_module_system_config_t *config)
{
    system_context_t *context = calloc(1, sizeof(*context));
    if (!context) {
        return ESP_ERR_NO_MEM;
    }
    if (config) {
        context->time_sync = config->time_sync;
        context->request_storage_format = config->request_storage_format;
        context->storage_format_ctx = config->storage_format_ctx;
    }
    const esp_timer_create_args_t args = {.callback = system_restart_cb, .name = "lua_restart"};
    esp_err_t err = esp_timer_create(&args, &context->restart);
    if (err == ESP_OK) {
        err = claw_lua_runtime_register_module(runtime, "system", luaopen_system, context, system_delete);
    }
    if (err != ESP_OK) {
        system_delete(context);
    }
    return err;
}
