/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_surface.h"

#include <string.h>
#include "lauxlib.h"
#include "lua_display_context.h"
#include "lua_display_paint.h"
#include "lua_module_display.h"

#define SURFACE_MAX_DIMENSION 4096
#define SURFACE_USER_VALUES 1 /* the cached context */

typedef struct {
    canvas2d_format_t canvas;      /*!< Drawing format */
    canvas2d_image_format_t image; /*!< Same pixels described as an image source */
    size_t bytes_per_pixel;        /*!< Packed pixel size */
} surface_format_t;

static const surface_format_t s_formats[LUA_DISPLAY_SURFACE_FORMAT_COUNT] = {
    [LUA_DISPLAY_SURFACE_RGB565] = {CANVAS2D_FORMAT_RGB565, CANVAS2D_IMAGE_RGB565, 2},
    [LUA_DISPLAY_SURFACE_RGB888] = {CANVAS2D_FORMAT_BGR888, CANVAS2D_IMAGE_BGR888, 3},
    [LUA_DISPLAY_SURFACE_ARGB8888] = {CANVAS2D_FORMAT_ARGB8888, CANVAS2D_IMAGE_ARGB8888, 4},
};
static const char *const s_format_names[LUA_DISPLAY_SURFACE_FORMAT_COUNT + 1] = {
    [LUA_DISPLAY_SURFACE_RGB565] = "rgb565", [LUA_DISPLAY_SURFACE_RGB888] = "rgb888",
    [LUA_DISPLAY_SURFACE_ARGB8888] = "argb8888",
};

canvas2d_format_t lua_display_surface_format(const lua_display_surface_t *surface)
{
    return s_formats[surface->format].canvas;
}

static lua_display_surface_t *surface_check(lua_State *L, int index)
{
    lua_display_surface_t *surface = luaL_checkudata(L, index, LUA_DISPLAY_SURFACE_MT);
    if (!surface->canvas) {
        luaL_error(L, "display OffscreenCanvas is closed");
    }
    return surface;
}

esp_err_t lua_display_borrow_surface(lua_State *L, int index, canvas2d_image_t *out)
{
    if (!L || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (canvas2d_image_t) {
        0
    };
    lua_display_surface_t *surface = luaL_testudata(L, index, LUA_DISPLAY_SURFACE_MT);
    if (!surface) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!surface->canvas) {
        return ESP_ERR_INVALID_STATE;
    }
    const surface_format_t *format = &s_formats[surface->format];
    *out = (canvas2d_image_t) {
        .pixels = surface->pixels,
        .length = surface->bytes,
        .stride = (size_t)surface->width * format->bytes_per_pixel,
        .width = surface->width,
        .height = surface->height,
        .format = format->image,
    };
    return ESP_OK;
}

static void release(lua_State *L, lua_display_surface_t *surface)
{
    canvas2d_delete(surface->canvas);
    surface->canvas = NULL;
    if (surface->pixels) {
        void *ud;
        lua_Alloc alloc = lua_getallocf(L, &ud);
        alloc(ud, surface->pixels, surface->bytes, 0);
        surface->pixels = NULL;
    }
}

static int surface_close(lua_State *L)
{
    release(L, luaL_checkudata(L, 1, LUA_DISPLAY_SURFACE_MT));
    return 0;
}

static int surface_new(lua_State *L)
{
    int width = lua_display_check_int(L, 1, "width"), height = lua_display_check_int(L, 2, "height");
    static const char *const fields[] = {"format", NULL};
    lua_display_surface_format_t format = LUA_DISPLAY_SURFACE_ARGB8888;
    if (!lua_isnoneornil(L, 3)) {
        luaL_checktype(L, 3, LUA_TTABLE);
        lua_display_check_fields(L, 3, "OffscreenCanvas", fields);
        format = (lua_display_surface_format_t)lua_display_field_option(L, 3, "format", s_format_names,
                                                                        LUA_DISPLAY_SURFACE_ARGB8888);
    }
    if (width < 1 || height < 1 || width > SURFACE_MAX_DIMENSION || height > SURFACE_MAX_DIMENSION) {
        return luaL_error(L, "display OffscreenCanvas size must be in [1, %d]", SURFACE_MAX_DIMENSION);
    }
    lua_display_surface_t *surface = lua_newuserdatauv(L, sizeof(*surface), SURFACE_USER_VALUES);
    *surface = (lua_display_surface_t) {
        .width = width, .height = height, .format = format
    };
    luaL_setmetatable(L, LUA_DISPLAY_SURFACE_MT);
    size_t stride = (size_t)width * s_formats[format].bytes_per_pixel;
    void *ud;
    lua_Alloc alloc = lua_getallocf(L, &ud);
    /* Allocated through Lua so the pixels count against the script memory budget. */
    surface->pixels = alloc(ud, NULL, 0, stride * (size_t)height);
    if (!surface->pixels) {
        return lua_display_error(L, "OffscreenCanvas", ESP_ERR_NO_MEM);
    }
    surface->bytes = stride * (size_t)height;
    esp_err_t err = canvas2d_create(&(canvas2d_config_t) {
        .pixels = surface->pixels, .width = width, .height = height, .stride = stride,
        .format = s_formats[format].canvas,
    }, &surface->canvas);
    if (err != ESP_OK) {
        release(L, surface);
        return lua_display_error(L, "OffscreenCanvas", err);
    }
    canvas2d_clear(surface->canvas, (canvas2d_color_t) {
        0
    });
    return 1;
}

static int surface_info(lua_State *L)
{
    lua_display_surface_t *surface = surface_check(L, 1);
    lua_createtable(L, 0, 3);
    lua_pushinteger(L, surface->width);
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, surface->height);
    lua_setfield(L, -2, "height");
    lua_pushstring(L, s_format_names[surface->format]);
    lua_setfield(L, -2, "format");
    return 1;
}

static int surface_get_context(lua_State *L)
{
    return lua_display_context_get(L, false, surface_check(L, 1));
}

/* Methods first, then the read-only width and height properties. */
static int surface_index(lua_State *L)
{
    lua_pushvalue(L, 2);
    if (lua_rawget(L, lua_upvalueindex(1)) != LUA_TNIL) {
        return 1;
    }
    static const char *const names[] = {"width", "height", "getContext", "info", "close", NULL};
    const char *key = lua_type(L, 2) == LUA_TSTRING ? lua_tostring(L, 2) : "?";
    lua_display_surface_t *surface = luaL_checkudata(L, 1, LUA_DISPLAY_SURFACE_MT);
    if (strcmp(key, "width") == 0) {
        lua_pushinteger(L, surface->width);
    } else if (strcmp(key, "height") == 0) {
        lua_pushinteger(L, surface->height);
    } else {
        return lua_display_unknown_name(L, "OffscreenCanvas", "field", key, names, false);
    }
    return 1;
}

static const luaL_Reg s_surface_methods[] = {
    {"getContext", surface_get_context}, {"info", surface_info}, {"close", surface_close},
    {NULL, NULL},
};

void lua_display_surface_register(lua_State *L)
{
    if (luaL_newmetatable(L, LUA_DISPLAY_SURFACE_MT)) {
        lua_pushcfunction(L, surface_close);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, surface_close);
        lua_setfield(L, -2, "__close");
        lua_newtable(L);
        luaL_setfuncs(L, s_surface_methods, 0);
        lua_pushcclosure(L, surface_index, 1);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
    lua_pushcfunction(L, surface_new);
    lua_setfield(L, -2, "OffscreenCanvas");
}
