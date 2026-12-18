/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_profile.h"

#include <stdbool.h>
#include "claw_lua_module.h"
#include "esp_timer.h"
#include "lauxlib.h"
#include "lua_display_context.h"
#include "lua_display_screen.h"

#define PROFILE_UV_STATE 1
#define PROFILE_UV_METHOD 2
#define PROFILE_UV_CATEGORY 3

typedef enum {
    PROFILE_CLEAR = 0,
    PROFILE_SHAPE,
    PROFILE_PATH,
    PROFILE_SHADOW,
    PROFILE_TEXT,
    PROFILE_IMAGE,
    PROFILE_MESH,
    PROFILE_CATEGORY_COUNT,
} profile_category_t;

typedef struct {
    bool enabled;
    uint32_t us[PROFILE_CATEGORY_COUNT];
    uint32_t calls[PROFILE_CATEGORY_COUNT];
} profile_t;

typedef struct {
    const char *name;
    profile_category_t category;
} profile_method_t;

static const char *const s_category_names[PROFILE_CATEGORY_COUNT] = {
    [PROFILE_CLEAR] = "clear", [PROFILE_SHAPE] = "shape", [PROFILE_PATH] = "path", [PROFILE_SHADOW] = "shadow",
    [PROFILE_TEXT] = "text", [PROFILE_IMAGE] = "image", [PROFILE_MESH] = "mesh",
};

static const profile_method_t s_methods[] = {
    {"clearRect", PROFILE_CLEAR}, {"fillRect", PROFILE_SHAPE}, {"strokeRect", PROFILE_SHAPE},
    {"fillRoundRect", PROFILE_SHAPE}, {"strokeRoundRect", PROFILE_SHAPE}, {"fillCircle", PROFILE_SHAPE},
    {"strokeCircle", PROFILE_SHAPE}, {"strokeArc", PROFILE_SHAPE}, {"line", PROFILE_SHAPE},
    {"fillTriangle", PROFILE_SHAPE}, {"fillPolygon", PROFILE_SHAPE}, {"fill", PROFILE_PATH},
    {"stroke", PROFILE_PATH}, {"fillShadow", PROFILE_SHADOW}, {"fillText", PROFILE_TEXT},
    {"measureText", PROFILE_TEXT}, {"fillTextBox", PROFILE_TEXT}, {"measureTextBox", PROFILE_TEXT},
    {"drawImage", PROFILE_IMAGE}, {"blit", PROFILE_IMAGE}, {"drawMesh", PROFILE_MESH},
};

static const char s_profile_key = 0;

static profile_t *get_profile(lua_State *L)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_profile_key);
    profile_t *profile = lua_touserdata(L, -1);
    lua_pop(L, 1);
    return profile;
}

void lua_display_profile_open(lua_State *L)
{
    if (get_profile(L)) {
        return;
    }
    profile_t *profile = lua_newuserdatauv(L, sizeof(*profile), 0);
    *profile = (profile_t) {
        0
    };
    lua_rawsetp(L, LUA_REGISTRYINDEX, &s_profile_key);
}

static int profiled_call(lua_State *L)
{
    profile_t *profile = lua_touserdata(L, lua_upvalueindex(PROFILE_UV_STATE));
    lua_Integer category = lua_tointeger(L, lua_upvalueindex(PROFILE_UV_CATEGORY));
    int args = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(PROFILE_UV_METHOD));
    lua_insert(L, 1);
    int64_t started = esp_timer_get_time();
    if (lua_pcall(L, args, LUA_MULTRET, 0) != LUA_OK) {
        claw_lua_runtime_check_interrupt(L);
        /* The wrapped method located its error at this C wrapper; locate it at the script instead. */
        if (lua_type(L, -1) == LUA_TSTRING) {
            luaL_where(L, 1);
            lua_insert(L, -2);
            lua_concat(L, 2);
        }
        return lua_error(L);
    }
    profile->us[category] += (uint32_t)(esp_timer_get_time() - started);
    profile->calls[category]++;
    return lua_gettop(L);
}

/* Wrap or unwrap the profiled draw methods in the context method table. */
static void patch_methods(lua_State *L, bool enable)
{
    luaL_getmetatable(L, LUA_DISPLAY_CONTEXT_MT);
    lua_getfield(L, -1, LUA_DISPLAY_CONTEXT_METHODS_FIELD);
    int methods = lua_gettop(L);
    for (size_t i = 0; i < sizeof(s_methods) / sizeof(s_methods[0]); ++i) {
        lua_pushstring(L, s_methods[i].name);
        lua_rawget(L, methods);
        bool wrapped = lua_tocfunction(L, -1) == profiled_call;
        if (enable && !wrapped) {
            lua_rawgetp(L, LUA_REGISTRYINDEX, &s_profile_key);
            lua_insert(L, -2);
            lua_pushinteger(L, s_methods[i].category);
            lua_pushcclosure(L, profiled_call, PROFILE_UV_CATEGORY);
            lua_setfield(L, methods, s_methods[i].name);
        } else if (!enable && wrapped) {
            lua_getupvalue(L, -1, PROFILE_UV_METHOD);
            lua_setfield(L, methods, s_methods[i].name);
            lua_pop(L, 1);
        } else {
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 2);
}

static void reset(profile_t *profile)
{
    *profile = (profile_t) {
        .enabled = profile->enabled
    };
}

int lua_display_profile_method(lua_State *L)
{
    (void)lua_display_check_screen(L);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    profile_t *profile = get_profile(L);
    profile->enabled = lua_toboolean(L, 2);
    patch_methods(L, profile->enabled);
    reset(profile);
    return 0;
}

void lua_display_profile_frame_start(lua_State *L)
{
    profile_t *profile = get_profile(L);
    if (profile->enabled) {
        reset(profile);
    }
}

void lua_display_profile_push(lua_State *L, uint32_t draw_us)
{
    const profile_t *profile = get_profile(L);
    if (!profile->enabled) {
        return;
    }
    uint32_t total = 0;
    lua_createtable(L, 0, PROFILE_CATEGORY_COUNT + 1);
    for (int i = 0; i < PROFILE_CATEGORY_COUNT; ++i) {
        if (profile->calls[i] == 0) {
            continue;
        }
        total += profile->us[i];
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, profile->us[i]);
        lua_setfield(L, -2, "us");
        lua_pushinteger(L, profile->calls[i]);
        lua_setfield(L, -2, "calls");
        lua_setfield(L, -2, s_category_names[i]);
    }
    lua_createtable(L, 0, 1);
    lua_pushinteger(L, draw_us > total ? draw_us - total : 0);
    lua_setfield(L, -2, "us");
    lua_setfield(L, -2, "other");
    lua_setfield(L, -2, "cost");
}
