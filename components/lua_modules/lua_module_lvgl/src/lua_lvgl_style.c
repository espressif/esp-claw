/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

static void lua_lvgl_apply_color_style_field(lua_State *L, int index, lv_obj_t *obj, const char *field)
{
    lv_color_t color;

    lua_getfield(L, index, field);
    if (!lua_isnil(L, -1)) {
        if (lua_lvgl_parse_color(L, -1, &color) != ESP_OK) {
            luaL_error(L, "lvgl style '%s' must be a 0xRRGGBB number or '#RRGGBB' string", field);
        }
        if (strcmp(field, "bg_color") == 0) {
            lv_obj_set_style_bg_color(obj, color, 0);
        } else if (strcmp(field, "text_color") == 0) {
            lv_obj_set_style_text_color(obj, color, 0);
        } else if (strcmp(field, "border_color") == 0) {
            lv_obj_set_style_border_color(obj, color, 0);
        } else if (strcmp(field, "line_color") == 0) {
            lv_obj_set_style_line_color(obj, color, 0);
            lv_obj_set_style_arc_color(obj, color, 0);
        }
    }
    lua_pop(L, 1);
}

static void lua_lvgl_apply_style_int_field(lua_State *L, int index, lv_obj_t *obj, const char *field)
{
    int value;

    lua_getfield(L, index, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return;
    }
    if (!lua_isinteger(L, -1)) {
        luaL_error(L, "lvgl style '%s' must be an integer", field);
    }
    value = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);

    if (strcmp(field, "bg_opa") == 0) {
        lv_obj_set_style_bg_opa(obj, (lv_opa_t)value, 0);
    } else if (strcmp(field, "opa") == 0) {
        lv_obj_set_style_opa(obj, (lv_opa_t)value, 0);
    } else if (strcmp(field, "radius") == 0) {
        lv_obj_set_style_radius(obj, value, 0);
    } else if (strcmp(field, "border_width") == 0) {
        lv_obj_set_style_border_width(obj, value, 0);
    } else if (strcmp(field, "pad") == 0) {
        lv_obj_set_style_pad_all(obj, value, 0);
    } else if (strcmp(field, "pad_row") == 0) {
        lv_obj_set_style_pad_row(obj, value, 0);
    } else if (strcmp(field, "pad_column") == 0) {
        lv_obj_set_style_pad_column(obj, value, 0);
    } else if (strcmp(field, "line_width") == 0) {
        lv_obj_set_style_line_width(obj, value, 0);
    } else if (strcmp(field, "arc_width") == 0) {
        lv_obj_set_style_arc_width(obj, value, 0);
    }
}

static void lua_lvgl_apply_text_align_field(lua_State *L, int index, lv_obj_t *obj)
{
    static const struct {
        const char *name;
        lv_text_align_t align;
    } s_text_aligns[] = {
        {"auto",   LV_TEXT_ALIGN_AUTO},
        {"left",   LV_TEXT_ALIGN_LEFT},
        {"center", LV_TEXT_ALIGN_CENTER},
        {"right",  LV_TEXT_ALIGN_RIGHT},
    };
    const char *value;

    lua_getfield(L, index, "text_align");
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return;
    }
    value = lua_isstring(L, -1) ? lua_tostring(L, -1) : NULL;
    for (size_t i = 0; value && i < sizeof(s_text_aligns) / sizeof(s_text_aligns[0]); i++) {
        if (strcmp(value, s_text_aligns[i].name) == 0) {
            lua_pop(L, 1);
            lv_obj_set_style_text_align(obj, s_text_aligns[i].align, 0);
            return;
        }
    }
    luaL_error(L, "lvgl style 'text_align' must be auto, left, center, or right");
}

const char *const lua_lvgl_style_fields[] = {
    "bg_color", "text_color", "border_color", "line_color", "bg_opa", "opa", "radius", "border_width", "pad",
    "pad_row", "pad_column", "line_width", "arc_width", "text_align", "font", NULL,
};

void lua_lvgl_apply_style_opts_locked(lua_State *L, int index, lv_obj_t *obj)
{
    if (!lua_lvgl_opt_table(L, index)) {
        return;
    }

    lua_lvgl_apply_color_style_field(L, index, obj, "bg_color");
    lua_lvgl_apply_color_style_field(L, index, obj, "text_color");
    lua_lvgl_apply_color_style_field(L, index, obj, "border_color");
    lua_lvgl_apply_color_style_field(L, index, obj, "line_color");
    lua_lvgl_apply_style_int_field(L, index, obj, "bg_opa");
    lua_lvgl_apply_style_int_field(L, index, obj, "opa");
    lua_lvgl_apply_style_int_field(L, index, obj, "radius");
    lua_lvgl_apply_style_int_field(L, index, obj, "border_width");
    lua_lvgl_apply_style_int_field(L, index, obj, "pad");
    lua_lvgl_apply_style_int_field(L, index, obj, "pad_row");
    lua_lvgl_apply_style_int_field(L, index, obj, "pad_column");
    lua_lvgl_apply_style_int_field(L, index, obj, "line_width");
    lua_lvgl_apply_style_int_field(L, index, obj, "arc_width");
    lua_lvgl_apply_text_align_field(L, index, obj);
    lua_lvgl_apply_font_style_field(L, index, obj);
}

int lua_lvgl_set_style(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj;
    const char *obj_error = NULL;

    luaL_checktype(L, 2, LUA_TTABLE);
    lua_lvgl_check_opt_fields(L, 2, "style", LUA_LVGL_OPT_FIELDS(lua_lvgl_style_fields));
    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, NULL, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }
    lua_lvgl_apply_style_opts_locked(L, 2, obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

/* set_style is exposed as a method on every widget metatable via the base
 * method table in lua_lvgl_methods.c. */
