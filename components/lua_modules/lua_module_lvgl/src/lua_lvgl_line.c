/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

#define LINE_STACK_POINTS 16
#define LINE_MAX_POINTS 1024

typedef struct {
    lv_point_precise_t *points;
    uint32_t count;
} lua_lvgl_line_ext_t;

static void line_ext_free(void *ext)
{
    lua_lvgl_line_ext_t *line = (lua_lvgl_line_ext_t *)ext;

    if (!line) {
        return;
    }
    free(line->points);
    line->points = NULL;
    free(line);
}

static bool read_points_safe(lua_State *L, int index, lv_point_precise_t **out_points, uint32_t *out_count,
                             char *err, size_t err_sz)
{
    index = lua_absindex(L, index);
    *out_points = NULL;
    *out_count = 0;
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "line points must be a table");
        return false;
    }
    size_t n = lua_rawlen(L, index);
    if (n < 2 || n > LINE_MAX_POINTS) {
        snprintf(err, err_sz, "line requires 2 to 1024 points");
        return false;
    }
    lv_point_precise_t *points = malloc(n * sizeof(*points));
    if (!points) {
        snprintf(err, err_sz, "lvgl line points allocation failed");
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        lua_rawgeti(L, index, (lua_Integer)i + 1);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            free(points);
            snprintf(err, err_sz, "line point %zu must be {x, y}", i + 1);
            return false;
        }
        lua_pushliteral(L, "x");
        lua_rawget(L, -2);
        lua_Integer x = 0;
        if (!lua_isnil(L, -1)) {
            if (!lua_isinteger(L, -1)) {
                lua_pop(L, 2);
                free(points);
                snprintf(err, err_sz, "line x must be an integer");
                return false;
            }
            x = lua_tointeger(L, -1);
        }
        lua_pop(L, 1);
        lua_pushliteral(L, "y");
        lua_rawget(L, -2);
        lua_Integer y = 0;
        if (!lua_isnil(L, -1)) {
            if (!lua_isinteger(L, -1)) {
                lua_pop(L, 2);
                free(points);
                snprintf(err, err_sz, "line y must be an integer");
                return false;
            }
            y = lua_tointeger(L, -1);
        }
        lua_pop(L, 2);
        if (x < INT16_MIN || x > INT16_MAX || y < INT16_MIN || y > INT16_MAX) {
            free(points);
            snprintf(err, err_sz, "line coordinate out of range");
            return false;
        }
        points[i].x = (int32_t)x;
        points[i].y = (int32_t)y;
    }
    *out_points = points;
    *out_count = (uint32_t)n;
    return true;
}

bool lua_lvgl_build_line_points_safe(lua_State *L, int opts_index, lv_point_precise_t **out_points, uint32_t *out_count,
                                     char *err, size_t err_sz)
{
    lua_getfield(L, opts_index, "points");
    bool ok = read_points_safe(L, -1, out_points, out_count, err, err_sz);
    lua_pop(L, 1);
    return ok;
}

void *lua_lvgl_line_create_ext(lv_point_precise_t *points, uint32_t count, lua_lvgl_ext_free_fn *out_free)
{
    lua_lvgl_line_ext_t *line = (lua_lvgl_line_ext_t *)calloc(1, sizeof(*line));

    if (!line) {
        return NULL;
    }
    line->points = points;
    line->count = count;
    *out_free = line_ext_free;
    return line;
}

int lua_lvgl_line_set_points(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_point_precise_t *new_points = NULL;
    uint32_t count = 0;
    char err_buf[160] = {0};

    if (!read_points_safe(L, 2, &new_points, &count, err_buf, sizeof(err_buf))) {
        return luaL_error(L, "%s", err_buf);
    }
    lua_lvgl_line_ext_t *new_ext = (lua_lvgl_line_ext_t *)calloc(1, sizeof(*new_ext));
    if (!new_ext) {
        free(new_points);
        return luaL_error(L, "lvgl line ext allocation failed");
    }

    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        free(new_ext);
        free(new_points);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_obj_type_t type;
    const char *obj_error = NULL;
    lv_obj_t *obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj || type != LUA_LVGL_OBJ_LINE) {
        lua_lvgl_unlock(L);
        free(new_ext);
        free(new_points);
        return luaL_error(L, "%s", obj ? "lvgl widget type mismatch" : obj_error);
    }

    lua_lvgl_line_ext_t *line = (lua_lvgl_line_ext_t *)ud->record->ext;
    lv_obj_invalidate(obj);
    if (line && line->count == count && line->points) {
        memcpy(line->points, new_points, (size_t)count * sizeof(*new_points));
        free(new_points);
        free(new_ext);
        lv_line_set_points(obj, line->points, count);
    } else if (line) {
        lv_line_set_points(obj, new_points, count);
        free(line->points);
        line->points = new_points;
        line->count = count;
        free(new_ext);
    } else {
        new_ext->points = new_points;
        new_ext->count = count;
        lv_line_set_points(obj, new_points, count);
        lua_lvgl_record_set_ext(ud->record, new_ext, line_ext_free);
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}
