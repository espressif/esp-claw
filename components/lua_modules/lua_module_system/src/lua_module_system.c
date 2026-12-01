/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_internal.h"
#include <stdlib.h>
#include "claw_lua_module.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lauxlib.h"

system_context_t *system_context(lua_State *L)
{
    return claw_lua_module_context(L, SYSTEM_MODULE_NAME);
}

void system_set_count(lua_State *L, const char *field, uint64_t value)
{
    if (value <= (uint64_t)LUA_MAXINTEGER) {
        lua_pushinteger(L, (lua_Integer)value);
    } else {
        lua_pushnumber(L, (lua_Number)value);
    }
    lua_setfield(L, -2, field);
}

void system_set_text(lua_State *L, const char *field, const char *value)
{
    lua_pushstring(L, value);
    lua_setfield(L, -2, field);
}

void system_set_bool(lua_State *L, const char *field, bool value)
{
    lua_pushboolean(L, value);
    lua_setfield(L, -2, field);
}

bool system_sleep(lua_State *L, uint32_t wait_ms)
{
    while (wait_ms > 0) {
        if (claw_lua_runtime_stop_requested(L)) {
            return false;
        }
        uint32_t step = wait_ms > SYSTEM_WAIT_SLICE_MS ? SYSTEM_WAIT_SLICE_MS : wait_ms;
        vTaskDelay(pdMS_TO_TICKS(step));
        wait_ms -= step;
    }
    return !claw_lua_runtime_stop_requested(L);
}

uint32_t system_opt_field(lua_State *L, int index, const char *field, uint32_t fallback, uint32_t max_value)
{
    if (lua_isnoneornil(L, index)) {
        return fallback;
    }
    luaL_checktype(L, index, LUA_TTABLE);
    lua_getfield(L, index, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return fallback;
    }
    int valid = 0;
    lua_Integer value = lua_tointegerx(L, -1, &valid);
    if (!valid || value < 0 || (uint64_t)value > max_value) {
        luaL_argerror(L, index, lua_pushfstring(L, "%s must be an integer in 0..%d", field, (int)max_value));
    }
    lua_pop(L, 1);
    return (uint32_t)value;
}

int luaopen_system(lua_State *L)
{
    lua_newtable(L);
    system_add_info(L);
    system_add_tasks(L);
    system_add_net(L);
    system_add_power(L);
    return 1;
}

esp_err_t lua_module_system_register(claw_lua_runtime_handle_t runtime, const lua_module_system_config_t *config)
{
    system_context_t *context = calloc(1, sizeof(*context));
    if (!context) {
        return ESP_ERR_NO_MEM;
    }
    if (config) {
        context->config = *config;
    }
    esp_err_t err = claw_lua_runtime_register_module(runtime, SYSTEM_MODULE_NAME, luaopen_system, context, free);
    if (err != ESP_OK) {
        free(context);
    }
    return err;
}

static esp_err_t lua_module_system_install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_system_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_system_desc = {
    .id = SYSTEM_MODULE_NAME, .install = lua_module_system_install,
};
