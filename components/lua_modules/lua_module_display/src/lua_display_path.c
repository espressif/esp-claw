/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_path.h"

#include <math.h>
#include "lua_display_context.h"
#include "lua_display_paint.h"

#define DISPLAY_PATH_MT "display.Path2D"
#define HALF_PI 1.57079632679f
#define PI_F 3.14159265359f

esp_err_t lua_display_path_init(lua_State *L, lua_display_path_t *path)
{
    void *ud = NULL;
    lua_Alloc alloc = lua_getallocf(L, &ud);
    *path = (lua_display_path_t) {
        .shape = LUA_DISPLAY_PATH_EMPTY
    };
    /* Path storage comes from the Lua allocator, so it counts against the script memory budget. */
    return canvas2d_path_create(&(canvas2d_path_config_t) {
        .alloc = alloc, .alloc_ctx = ud,
    }, &path->handle);
}

void lua_display_path_release(lua_display_path_t *path)
{
    canvas2d_path_delete(path->handle);
    path->handle = NULL;
}

void lua_display_path_clear(lua_display_path_t *path)
{
    canvas2d_path_reset(path->handle);
    path->shape = LUA_DISPLAY_PATH_EMPTY;
}

lua_display_path_t *lua_display_test_path(lua_State *L, int index)
{
    lua_display_path_t *path = luaL_testudata(L, index, DISPLAY_PATH_MT);
    if (path && !path->handle) {
        luaL_error(L, "display Path2D is released");
    }
    return path;
}

/* The path of a Path2D or of a context's current path at argument 1. */
static lua_display_path_t *self_path(lua_State *L)
{
    lua_display_path_t *path = lua_display_test_path(L, 1);
    return path ? path : lua_display_context_path(L, 1);
}

static int path_result(lua_State *L, const char *operation, esp_err_t err)
{
    return err == ESP_OK ? 0 : lua_display_error(L, operation, err);
}

static void check_floats(lua_State *L, int first, const char *const names[], int count, float *out)
{
    for (int i = 0; i < count; ++i) {
        out[i] = lua_display_check_float(L, first + i, names[i]);
    }
}

static int path_move_to(lua_State *L)
{
    static const char *const names[] = {"x", "y"};
    float v[2];
    lua_display_path_t *path = self_path(L);
    check_floats(L, 2, names, 2, v);
    path->shape = LUA_DISPLAY_PATH_OTHER;
    return path_result(L, "moveTo", canvas2d_path_move_to(path->handle, v[0], v[1]));
}

static int path_line_to(lua_State *L)
{
    static const char *const names[] = {"x", "y"};
    float v[2];
    lua_display_path_t *path = self_path(L);
    check_floats(L, 2, names, 2, v);
    path->shape = LUA_DISPLAY_PATH_OTHER;
    return path_result(L, "lineTo", canvas2d_path_line_to(path->handle, v[0], v[1]));
}

static int path_quadratic_curve_to(lua_State *L)
{
    static const char *const names[] = {"cpx", "cpy", "x", "y"};
    float v[4];
    lua_display_path_t *path = self_path(L);
    check_floats(L, 2, names, 4, v);
    path->shape = LUA_DISPLAY_PATH_OTHER;
    esp_err_t err = canvas2d_path_quad_to(path->handle, v[0], v[1], v[2], v[3]);
    if (err == ESP_ERR_INVALID_STATE) {
        /* With no current point the curve starts at its control point, as in HTML Canvas. */
        err = canvas2d_path_move_to(path->handle, v[0], v[1]);
        err = err == ESP_OK ? canvas2d_path_quad_to(path->handle, v[0], v[1], v[2], v[3]) : err;
    }
    return path_result(L, "quadraticCurveTo", err);
}

static int path_bezier_curve_to(lua_State *L)
{
    static const char *const names[] = {"cp1x", "cp1y", "cp2x", "cp2y", "x", "y"};
    float v[6];
    lua_display_path_t *path = self_path(L);
    check_floats(L, 2, names, 6, v);
    path->shape = LUA_DISPLAY_PATH_OTHER;
    esp_err_t err = canvas2d_path_cubic_to(path->handle, v[0], v[1], v[2], v[3], v[4], v[5]);
    if (err == ESP_ERR_INVALID_STATE) {
        err = canvas2d_path_move_to(path->handle, v[0], v[1]);
        err = err == ESP_OK ? canvas2d_path_cubic_to(path->handle, v[0], v[1], v[2], v[3], v[4], v[5]) : err;
    }
    return path_result(L, "bezierCurveTo", err);
}

static int path_arc(lua_State *L)
{
    static const char *const names[] = {"x", "y", "radius", "startAngle", "endAngle"};
    float v[5];
    lua_display_path_t *path = self_path(L);
    check_floats(L, 2, names, 5, v);
    bool ccw = lua_toboolean(L, 7);
    if (v[2] < 0) {
        return luaL_error(L, "display arc radius must not be negative");
    }
    path->shape = LUA_DISPLAY_PATH_OTHER;
    return path_result(L, "arc", canvas2d_path_arc(path->handle, v[0], v[1], v[2], v[3], v[4], ccw));
}

static esp_err_t add_rect(canvas2d_path_handle_t path, float x, float y, float w, float h)
{
    esp_err_t err = canvas2d_path_move_to(path, x, y);
    err = err == ESP_OK ? canvas2d_path_line_to(path, x + w, y) : err;
    err = err == ESP_OK ? canvas2d_path_line_to(path, x + w, y + h) : err;
    err = err == ESP_OK ? canvas2d_path_line_to(path, x, y + h) : err;
    if (err == ESP_OK) {
        canvas2d_path_close(path);
    }
    return err;
}

static int path_rect(lua_State *L)
{
    static const char *const names[] = {"x", "y", "width", "height"};
    float v[4];
    lua_display_path_t *path = self_path(L);
    check_floats(L, 2, names, 4, v);
    bool first = path->shape == LUA_DISPLAY_PATH_EMPTY;
    esp_err_t err = add_rect(path->handle, v[0], v[1], v[2], v[3]);
    path->shape = err == ESP_OK && first ? LUA_DISPLAY_PATH_RECT : LUA_DISPLAY_PATH_OTHER;
    if (path->shape == LUA_DISPLAY_PATH_RECT) {
        for (int i = 0; i < 4; ++i) {
            path->rect[i] = v[i];
        }
    }
    return path_result(L, "rect", err);
}

/* A single radius, given as a number or a one-element list. */
static float check_radius(lua_State *L, int index)
{
    if (lua_istable(L, index)) {
        if (lua_rawlen(L, index) != 1) {
            luaL_error(L, "display roundRect supports a single radius");
        }
        lua_rawgeti(L, index, 1);
        float radius = lua_display_check_float(L, -1, "radius");
        lua_pop(L, 1);
        return radius;
    }
    return lua_isnoneornil(L, index) ? 0 : lua_display_check_float(L, index, "radius");
}

static int path_round_rect(lua_State *L)
{
    static const char *const names[] = {"x", "y", "width", "height"};
    float v[4];
    lua_display_path_t *path = self_path(L);
    check_floats(L, 2, names, 4, v);
    float r = check_radius(L, 6);
    if (r < 0) {
        return luaL_error(L, "display roundRect radius must not be negative");
    }
    path->shape = LUA_DISPLAY_PATH_OTHER;
    float x = v[2] < 0 ? v[0] + v[2] : v[0], y = v[3] < 0 ? v[1] + v[3] : v[1], w = fabsf(v[2]), h = fabsf(v[3]);
    r = fminf(r, fminf(w, h) * 0.5f);
    if (!(r > 0)) {
        return path_result(L, "roundRect", add_rect(path->handle, x, y, w, h));
    }
    canvas2d_path_handle_t p = path->handle;
    esp_err_t err = canvas2d_path_move_to(p, x + r, y);
    err = err == ESP_OK ? canvas2d_path_arc(p, x + w - r, y + r, r, -HALF_PI, 0, false) : err;
    err = err == ESP_OK ? canvas2d_path_arc(p, x + w - r, y + h - r, r, 0, HALF_PI, false) : err;
    err = err == ESP_OK ? canvas2d_path_arc(p, x + r, y + h - r, r, HALF_PI, PI_F, false) : err;
    err = err == ESP_OK ? canvas2d_path_arc(p, x + r, y + r, r, PI_F, PI_F + HALF_PI, false) : err;
    if (err == ESP_OK) {
        canvas2d_path_close(p);
    }
    return path_result(L, "roundRect", err);
}

static int path_close(lua_State *L)
{
    canvas2d_path_close(self_path(L)->handle);
    return 0;
}

const luaL_Reg lua_display_path_methods[] = {
    {"moveTo", path_move_to}, {"lineTo", path_line_to}, {"quadraticCurveTo", path_quadratic_curve_to},
    {"bezierCurveTo", path_bezier_curve_to}, {"arc", path_arc}, {"rect", path_rect},
    {"roundRect", path_round_rect}, {"closePath", path_close},
    {NULL, NULL},
};

static int path_new(lua_State *L)
{
    lua_display_path_t *path = lua_newuserdatauv(L, sizeof(*path), 0);
    path->handle = NULL;
    luaL_setmetatable(L, DISPLAY_PATH_MT);
    esp_err_t err = lua_display_path_init(L, path);
    return err == ESP_OK ? 1 : lua_display_error(L, "Path2D", err);
}

static int path_gc(lua_State *L)
{
    lua_display_path_release(luaL_checkudata(L, 1, DISPLAY_PATH_MT));
    return 0;
}

void lua_display_path_open(lua_State *L)
{
    if (luaL_newmetatable(L, DISPLAY_PATH_MT)) {
        lua_pushcfunction(L, path_gc);
        lua_setfield(L, -2, "__gc");
        lua_newtable(L);
        luaL_setfuncs(L, lua_display_path_methods, 0);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
    lua_pushcfunction(L, path_new);
    lua_setfield(L, -2, "Path2D");
}
