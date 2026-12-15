/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_internal.h"
#include "claw_lua_module.h"
#include "lauxlib.h"

#define SYSTEM_RESTART_DEFAULT_DELAY_MS 500
#define SYSTEM_RESTART_MAX_DELAY_MS (24 * 60 * 60 * 1000)
#define SYSTEM_RESTART_DEFAULT_REASON "lua"
#define SYSTEM_RESTART_REASON_MAX 31
#define SYSTEM_RESTART_API "system.restart"

static int system_restart(lua_State *L)
{
    system_context_t *context = system_context(L);
    uint32_t delay_ms = system_opt_field(L, 1, "delay_ms", SYSTEM_RESTART_DEFAULT_DELAY_MS, SYSTEM_RESTART_MAX_DELAY_MS);
    const char *reason = SYSTEM_RESTART_DEFAULT_REASON;
    if (!lua_isnoneornil(L, 1)) {
        lua_getfield(L, 1, "reason");
        size_t length = 0;
        if (!lua_isnil(L, -1)) {
            reason = luaL_checklstring(L, -1, &length);
            if (length == 0 || length > SYSTEM_RESTART_REASON_MAX) {
                return luaL_error(L, "reason must be 1..%d bytes", SYSTEM_RESTART_REASON_MAX);
            }
        }
    }
    lua_createtable(L, 0, 2);
    lua_pushinteger(L, delay_ms); lua_setfield(L, -2, "delay_ms");
    lua_pushstring(L, reason); lua_setfield(L, -2, "reason");
    int denied = claw_lua_runtime_require_approval(L, SYSTEM_RESTART_API);
    if (denied) {
        return denied;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    esp_err_t err = claw_restart_request(context->config.restart, delay_ms, reason);
    if (err == ESP_ERR_INVALID_STATE) {
        return claw_lua_module_error(L, "busy", "a restart is already pending or in progress");
    }
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "restart_failed", esp_err_to_name(err));
    }
    lua_pushboolean(L, true);
    return 1;
}

static int system_cancel_restart(lua_State *L)
{
    system_context_t *context = system_context(L);
    esp_err_t err = claw_restart_cancel(context->config.restart);
    if (err == ESP_ERR_NOT_FOUND) {
        return claw_lua_module_error(L, "not_pending", "no restart is pending");
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return claw_lua_module_error(L, "busy", "the pending restart cannot be cancelled");
    }
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "cancel_failed", esp_err_to_name(err));
    }
    lua_pushboolean(L, true);
    return 1;
}

void system_add_power(lua_State *L)
{
    system_context_t *context = system_context(L);
    if (!context || !context->config.restart) {
        return;
    }
    lua_pushcfunction(L, system_restart);
    lua_setfield(L, -2, "restart");
    lua_pushcfunction(L, system_cancel_restart);
    lua_setfield(L, -2, "cancel_restart");
}
