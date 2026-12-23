/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_internal.h"

#include <stdlib.h>
#include <string.h>

#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include "claw_lua_wait.h"
#include "esp_timer.h"
#include "lauxlib.h"

#define THEME_APPLY_TIMEOUT_MS 30000
#define THEME_POLL_MS          50

static const lua_system_theme_config_t *theme_config(lua_State *L)
{
    const system_context_t *context = system_context(L);
    if (!context) {
        return NULL;
    }
    const lua_system_theme_config_t *theme = &context->config.theme;
    return theme->list && theme->current && theme->submit && theme->poll && theme->ctx ? theme : NULL;
}

static int theme_error(lua_State *L, esp_err_t err)
{
    switch (err) {
    case ESP_ERR_NOT_SUPPORTED:
        return claw_lua_module_error(L, "unsupported", "theme not supported on this display");
    case ESP_ERR_NOT_FOUND:
        return claw_lua_module_error(L, "not_found", "theme or theme resource not found");
    case ESP_ERR_INVALID_ARG:
        return claw_lua_module_error(L, "invalid_theme", "invalid theme ID or package");
    case ESP_ERR_TIMEOUT:
        return claw_lua_module_error(L, "timeout", "theme operation timed out");
    default:
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
}

static int theme_list_close(lua_State *L)
{
    claw_theme_info_t **items = lua_touserdata(L, 1);
    if (items && *items) {
        free(*items);
        *items = NULL;
    }
    return 0;
}

static int theme_list(lua_State *L)
{
    const lua_system_theme_config_t *config = theme_config(L);
    if (!config) {
        return theme_error(L, ESP_ERR_INVALID_STATE);
    }
    // Arm cleanup before acquiring the snapshot: Lua table and string allocations can raise.
    claw_theme_info_t **items = lua_newuserdatauv(L, sizeof(*items), 0);
    *items = NULL;
    lua_createtable(L, 0, 2);
    lua_pushcfunction(L, theme_list_close);
    lua_setfield(L, -2, "__close");
    lua_pushcfunction(L, theme_list_close);
    lua_setfield(L, -2, "__gc");
    lua_setmetatable(L, -2);
    lua_toclose(L, -1);

    size_t count = 0;
    esp_err_t err = config->list(items, &count);
    if (err != ESP_OK) {
        return theme_error(L, err);
    }
    claw_lua_json_new_array(L);
    for (size_t i = 0; i < count; ++i) {
        const claw_theme_info_t *item = &(*items)[i];
        lua_createtable(L, 0, 2);
        system_set_text(L, "id", item->id);
        system_set_text(L, "name", item->name);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

static int theme_current(lua_State *L)
{
    const lua_system_theme_config_t *config = theme_config(L);
    if (!config) {
        return theme_error(L, ESP_ERR_INVALID_STATE);
    }
    claw_theme_info_t current;
    esp_err_t err = config->current(&current);
    if (err != ESP_OK) {
        return theme_error(L, err);
    }
    lua_pushstring(L, current.id);
    return 1;
}

static int theme_apply(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TSTRING);
    size_t length = 0;
    const char *id = luaL_checklstring(L, 1, &length);
    luaL_argcheck(L, length && length < CLAW_THEME_ID_CAPACITY && strlen(id) == length, 1,
                  "expected a non-empty theme ID within the size limit and without NUL bytes");
    const lua_system_theme_config_t *config = theme_config(L);
    if (!config) {
        return theme_error(L, ESP_ERR_INVALID_STATE);
    }
    claw_lua_runtime_check_interrupt(L);
    uint32_t operation = 0;
    esp_err_t err = config->submit(config->ctx, id, &operation);
    if (err == ESP_ERR_INVALID_STATE) {
        return claw_lua_module_error(L, "busy", "settings are busy; retry later");
    }
    if (err != ESP_OK) {
        return theme_error(L, err);
    }

    // Only the settings coordinator owns the change; cancellation stops waiting, not the operation.
    int64_t deadline_us = esp_timer_get_time() + (int64_t)THEME_APPLY_TIMEOUT_MS * 1000;
    for (;;) {
        claw_lua_runtime_check_interrupt(L);
        bool done = false;
        esp_err_t result = ESP_OK;
        err = config->poll(config->ctx, operation, &done, &result);
        if (err == ESP_ERR_NOT_FOUND) {
            return claw_lua_module_error(L, "busy", "a later settings change replaced this operation");
        }
        if (err != ESP_OK) {
            return theme_error(L, err);
        }
        if (done) {
            if (result != ESP_OK) {
                return theme_error(L, result);
            }
            break;
        }
        if (esp_timer_get_time() >= deadline_us) {
            return claw_lua_module_error(L, "timeout", "theme change still pending; check system.theme.current() later");
        }
        claw_lua_sleep_ms(L, THEME_POLL_MS);
    }

    // A saved setting alone does not prove that the requested theme is active.
    claw_theme_info_t current;
    err = config->current(&current);
    if (err != ESP_OK) {
        return theme_error(L, err);
    }
    if (strcmp(current.id, id)) {
        return claw_lua_module_error(L, "failed", "the requested theme is not active");
    }
    lua_pushboolean(L, true);
    return 1;
}

void system_add_theme(lua_State *L)
{
    if (!theme_config(L)) {
        return;
    }
    static const luaL_Reg funcs[] = {
        {"list", theme_list},
        {"current", theme_current},
        {"apply", theme_apply},
        {NULL, NULL},
    };
    luaL_newlib(L, funcs);
    lua_setfield(L, -2, "theme");
}
