/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_internal.h"

#include "claw_lua_module.h"
#include "lauxlib.h"

static const lua_system_backlight_config_t *backlight_cfg(lua_State *L)
{
    const system_context_t *context = system_context(L);
    if (!context) {
        return NULL;
    }
    const lua_system_backlight_config_t *cfg = &context->config.backlight;
    return cfg->get_info && cfg->set_live ? cfg : NULL;
}

static int backlight_info(lua_State *L)
{
    const lua_system_backlight_config_t *cfg = backlight_cfg(L);
    if (!cfg) {
        return claw_lua_module_error(L, "unsupported", "backlight control unavailable");
    }
    lua_system_backlight_info_t info = {0};
    esp_err_t err = cfg->get_info(&info);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
    lua_createtable(L, 0, 3);
    system_set_bool(L, "supported", info.supported);
    system_set_bool(L, "dimmable", info.dimmable);
    lua_pushinteger(L, info.brightness);
    lua_setfield(L, -2, "brightness");
    return 1;
}

static int backlight_get(lua_State *L)
{
    const lua_system_backlight_config_t *cfg = backlight_cfg(L);
    if (!cfg) {
        return claw_lua_module_error(L, "unsupported", "backlight control unavailable");
    }
    lua_system_backlight_info_t info = {0};
    esp_err_t err = cfg->get_info(&info);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
    lua_pushinteger(L, info.brightness);
    return 1;
}

static int backlight_set(lua_State *L)
{
    lua_Integer percent = luaL_checkinteger(L, 1);
    luaL_argcheck(L, percent >= 1 && percent <= 100, 1, "brightness must be in 1..100");
    const lua_system_backlight_config_t *cfg = backlight_cfg(L);
    if (!cfg) {
        return claw_lua_module_error(L, "unsupported", "backlight control unavailable");
    }
    esp_err_t err = cfg->set_live((uint8_t)percent);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        return claw_lua_module_error(L, "unsupported", "backlight hardware not available");
    }
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
    lua_pushboolean(L, true);
    return 1;
}

static int system_haptic_click(lua_State *L)
{
    const system_context_t *context = system_context(L);
    bool played = context && context->config.haptic_click ? context->config.haptic_click() : false;
    lua_pushboolean(L, played);
    return 1;
}

void system_add_controls(lua_State *L)
{
    if (backlight_cfg(L)) {
        static const luaL_Reg bl_funcs[] = {
            {"info", backlight_info},
            {"get", backlight_get},
            {"set", backlight_set},
            {NULL, NULL},
        };
        luaL_newlib(L, bl_funcs);
        lua_setfield(L, -2, "backlight");
    }
    lua_pushcfunction(L, system_haptic_click);
    lua_setfield(L, -2, "haptic_click");
}
