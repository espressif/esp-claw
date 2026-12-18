/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

void lua_lvgl_apply_flex_spec_locked(lv_obj_t *obj, const lua_lvgl_flex_spec_t *spec)
{
    if (spec->has_flow) {
        lv_obj_set_flex_flow(obj, spec->flow);
    }
    if (spec->has_main || spec->has_cross || spec->has_track) {
        lv_flex_align_t main_align = spec->has_main ? spec->main_align : lv_obj_get_style_flex_main_place(obj, LV_PART_MAIN);
        lv_flex_align_t cross_align = spec->has_cross ? spec->cross_align : lv_obj_get_style_flex_cross_place(obj, LV_PART_MAIN);
        lv_flex_align_t track_align = spec->has_track ? spec->track_align : lv_obj_get_style_flex_track_place(obj, LV_PART_MAIN);
        lv_obj_set_flex_align(obj, main_align, cross_align, track_align);
    }
    if (spec->has_grow) {
        lv_obj_set_flex_grow(obj, spec->grow);
    }
}

void lua_lvgl_apply_grid_spec_locked(lua_lvgl_obj_record_t *record, lua_lvgl_grid_spec_t *spec)
{
    lv_obj_t *obj = record->obj;

    if (!record->grid) {
        record->grid = (lua_lvgl_grid_tracks_t *)calloc(1, sizeof(*record->grid));
        if (!record->grid) {
            free(spec->cols);
            free(spec->rows);
            spec->cols = NULL;
            spec->rows = NULL;
            return;
        }
    } else {
        free(record->grid->cols);
        free(record->grid->rows);
    }
    record->grid->cols = spec->cols;
    record->grid->rows = spec->rows;
    spec->cols = NULL;
    spec->rows = NULL;
    lv_obj_set_grid_dsc_array(obj, record->grid->cols, record->grid->rows);
    if (spec->has_col_align || spec->has_row_align) {
        lv_grid_align_t col_align = spec->has_col_align ? spec->col_align : LV_GRID_ALIGN_START;
        lv_grid_align_t row_align = spec->has_row_align ? spec->row_align : LV_GRID_ALIGN_START;
        lv_obj_set_grid_align(obj, col_align, row_align);
    }
}

void lua_lvgl_apply_grid_cell_spec_locked(lv_obj_t *obj, const lua_lvgl_grid_cell_spec_t *spec)
{
    lv_obj_set_grid_cell(obj, spec->col_align, spec->col - 1, spec->col_span,
                         spec->row_align, spec->row - 1, spec->row_span);
}

void lua_lvgl_apply_scroll_spec_locked(lv_obj_t *obj, const lua_lvgl_scroll_spec_t *spec)
{
    if (spec->has_dir) {
        lv_obj_set_scroll_dir(obj, spec->dir);
        if (spec->dir == LV_DIR_NONE) {
            lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
        } else {
            lv_obj_add_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
        }
    }
    if (spec->has_scrollbar) {
        lv_obj_set_scrollbar_mode(obj, spec->scrollbar);
    }
    if (spec->has_snap_x) {
        lv_obj_set_scroll_snap_x(obj, spec->snap_x);
    }
    if (spec->has_snap_y) {
        lv_obj_set_scroll_snap_y(obj, spec->snap_y);
    }
}

int lua_lvgl_set_flex(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_flex_spec_t spec;
    lv_obj_t *obj;

    lua_lvgl_parse_flex_table(L, 2, &spec);
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lua_lvgl_apply_flex_spec_locked(obj, &spec);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_flex_grow(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer grow = luaL_checkinteger(L, 2);
    lv_obj_t *obj;

    luaL_argcheck(L, grow >= 0 && grow <= 255, 2, "grow must be in [0, 255]");
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lv_obj_set_flex_grow(obj, (uint8_t)grow);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_grid(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_grid_spec_t spec;
    const char *obj_error = NULL;
    esp_err_t err;
    lv_obj_t *obj;

    lua_lvgl_parse_grid_table(L, 2, &spec);
    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        free(spec.cols);
        free(spec.rows);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, NULL, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        free(spec.cols);
        free(spec.rows);
        return luaL_error(L, "%s", obj_error);
    }
    lua_lvgl_apply_grid_spec_locked(ud->record, &spec);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_grid_cell(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_grid_cell_spec_t spec;
    lv_obj_t *obj;

    lua_lvgl_parse_grid_cell_table(L, 2, &spec);
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lua_lvgl_apply_grid_cell_spec_locked(obj, &spec);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_scroll(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_scroll_spec_t spec;
    lv_obj_t *obj;

    lua_lvgl_parse_scroll_table(L, 2, &spec);
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lua_lvgl_apply_scroll_spec_locked(obj, &spec);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_scroll_to(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t x = (int32_t)luaL_checkinteger(L, 2);
    int32_t y = (int32_t)luaL_checkinteger(L, 3);
    bool anim = lua_toboolean(L, 4);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    lv_obj_scroll_to(obj, x, y, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_scroll_to_x(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t x = (int32_t)luaL_checkinteger(L, 2);
    bool anim = lua_toboolean(L, 3);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    lv_obj_scroll_to_x(obj, x, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_scroll_to_y(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t y = (int32_t)luaL_checkinteger(L, 2);
    bool anim = lua_toboolean(L, 3);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    lv_obj_scroll_to_y(obj, y, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_scroll_to_view(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    bool anim = lua_toboolean(L, 2);
    bool recursive = lua_isnoneornil(L, 3) ? true : lua_toboolean(L, 3);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    if (recursive) {
        lv_obj_scroll_to_view_recursive(obj, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    } else {
        lv_obj_scroll_to_view(obj, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_get_scroll(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    int32_t x = lv_obj_get_scroll_x(obj);
    int32_t y = lv_obj_get_scroll_y(obj);

    lua_lvgl_unlock(L);
    lua_pushinteger(L, x);
    lua_pushinteger(L, y);
    return 2;
}

int lua_lvgl_get_scroll_end(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lv_point_t pt = {0, 0};

    lv_obj_get_scroll_end(obj, &pt);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, pt.x);
    lua_pushinteger(L, pt.y);
    return 2;
}

int lua_lvgl_align(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *align_value = luaL_checkstring(L, 2);
    int x = (int)luaL_optinteger(L, 3, 0);
    int y = (int)luaL_optinteger(L, 4, 0);
    lv_align_t align;
    lv_obj_t *obj;

    if (lua_lvgl_parse_align(align_value, &align) != ESP_OK) {
        return luaL_error(L, "lvgl align must be top_left, top_mid, top_right, bottom_left, bottom_mid, bottom_right, left_mid, right_mid, or center");
    }
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lv_obj_align(obj, align, x, y);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_align_to(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_obj_ud_t *base_ud = lua_lvgl_check_ud(L, 2);
    const char *align_value = luaL_checkstring(L, 3);
    int x = (int)luaL_optinteger(L, 4, 0);
    int y = (int)luaL_optinteger(L, 5, 0);
    lv_align_t align;
    const char *obj_error = NULL;
    esp_err_t err;
    lv_obj_t *obj;
    lv_obj_t *base;

    if (lua_lvgl_parse_align(align_value, &align) != ESP_OK) {
        return luaL_error(L, "lvgl align must be top_left, top_mid, top_right, bottom_left, bottom_mid, bottom_right, left_mid, right_mid, or center");
    }
    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, NULL, &obj_error);
    base = obj ? lua_lvgl_validate_ud_locked(base_ud, NULL, &obj_error) : NULL;
    if (!obj || !base) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }
    lv_obj_align_to(obj, base, align, x, y);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_center(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_ANY, lv_obj_center);
}

int lua_lvgl_update_layout(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    lv_obj_update_layout(obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}
