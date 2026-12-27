/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_sim.h"
#include "claw_lua_module.h"
#include "display_core.h"
#include "esp_log.h"
#include "lauxlib.h"
#include "lua_display_context.h"
#include "lua_display_paint.h"
#include "lua_display_screen.h"

static const char *TAG = "lua_display";
static char s_registry_screen_key;

/* The browser runs one Lua state, so the pinned screen in its registry is the whole module state. */
static lua_display_screen_t *pinned_screen(lua_State *L)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_registry_screen_key);
    lua_display_screen_t *screen = luaL_testudata(L, -1, LUA_DISPLAY_SCREEN_MT);
    lua_pop(L, 1);
    return screen && (screen->handle || screen->pending_session) ? screen : NULL;
}

static void pin_screen(lua_State *L, int index)
{
    if (index != 0) {
        lua_pushvalue(L, index);
    } else {
        lua_pushboolean(L, false);
    }
    lua_rawsetp(L, LUA_REGISTRYINDEX, &s_registry_screen_key);
}

static int lua_display_close(lua_State *L)
{
    lua_display_screen_t *screen = luaL_checkudata(L, 1, LUA_DISPLAY_SCREEN_MT);
    bool owner = pinned_screen(L) == screen;
    esp_err_t err = lua_display_screen_stop(screen);
    if (err != ESP_OK) {
        return lua_display_error(L, "close", err);
    }
    if (owner) {
        pin_screen(L, 0);
    }
    return 0;
}

void sim_display_cleanup(lua_State *L)
{
    lua_display_screen_t *screen = pinned_screen(L);
    if (screen == NULL) {
        return;
    }
    esp_err_t err = lua_display_screen_stop(screen);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cleanup failed: %s", esp_err_to_name(err));
        return;
    }
    pin_screen(L, 0);
}

static int lua_display_open(lua_State *L)
{
    lua_display_check_open_args(L);
    if (pinned_screen(L) != NULL) {
        return claw_lua_module_error(L, "busy", "the display is used by another owner");
    }
    lua_display_screen_t *screen = lua_newuserdatauv(L, sizeof(*screen), LUA_DISPLAY_SCREEN_USER_VALUES);
    *screen = (lua_display_screen_t) {
        0
    };
    luaL_setmetatable(L, LUA_DISPLAY_SCREEN_MT);
    display_service_session_handle_t session = NULL;
    esp_err_t err = display_service_open(&(display_service_session_config_t) {
        .owner_name = "lua_display", .mode = DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW,
    }, &session);
    if (err == ESP_OK) {
        err = lua_display_screen_start(screen, session);
    }
    if (screen->handle || screen->pending_session) {
        /* Pin the owner until close or runtime cleanup, even if Lua drops its reference. */
        pin_screen(L, -1);
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return claw_lua_module_error(L, "busy", "the display is used by another owner");
    }
    if (err == ESP_ERR_NO_MEM) {
        return claw_lua_module_error(L, "no_memory", "not enough memory for the display");
    }
    if (err == ESP_ERR_NOT_SUPPORTED) {
        return claw_lua_module_error(L, "not_supported", "the display color depth is not supported");
    }
    return err == ESP_OK ? 1 : lua_display_error(L, "open", err);
}

static int lua_display_status(lua_State *L)
{
    bool opened = pinned_screen(L) != NULL;
    lua_createtable(L, 0, 2);
    lua_pushstring(L, opened ? "busy" : "available");
    lua_setfield(L, -2, "state");
    if (opened) {
        lua_pushstring(L, claw_lua_runtime_job_id(L));
        lua_setfield(L, -2, "job_id");
    }
    return 1;
}

static const luaL_Reg s_screen_metamethods[] = {
    {"__gc", lua_display_close}, {"__close", lua_display_close},
    {NULL, NULL},
};

static const luaL_Reg s_screen_methods[] = {
    {"close", lua_display_close},
    {NULL, NULL},
};

static const luaL_Reg s_module_functions[] = {
    {"open", lua_display_open}, {"status", lua_display_status},
    {NULL, NULL},
};

static const lua_display_frontend_t s_frontend = {
    .screen_metamethods = s_screen_metamethods, .screen_methods = s_screen_methods,
    .module_functions = s_module_functions,
};

int luaopen_display(lua_State *L)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_registry_screen_key);
    if (lua_isnil(L, -1)) {
        pin_screen(L, 0);
    }
    lua_pop(L, 1);
    lua_display_open_library(L, &s_frontend);
    return 1;
}
