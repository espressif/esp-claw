/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

lv_obj_t *lua_lvgl_find_child_by_class(lv_obj_t *parent, const lv_obj_class_t *cls)
{
    uint32_t count = lv_obj_get_child_count(parent);

    for (uint32_t i = 0; i < count; i++) {
        lv_obj_t *child = lv_obj_get_child(parent, (int32_t)i);
        if (child && lv_obj_check_type(child, cls)) {
            return child;
        }
    }
    return NULL;
}

int lua_lvgl_set_text(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    lua_lvgl_obj_type_t type;
    esp_err_t err = lua_lvgl_lock(L);
    lv_obj_t *obj;
    const char *obj_error = NULL;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }
    switch (type) {
    case LUA_LVGL_OBJ_LABEL:
    case LUA_LVGL_OBJ_LIST_TEXT:
        lv_label_set_text(obj, text);
        break;
    case LUA_LVGL_OBJ_BUTTON:
    case LUA_LVGL_OBJ_LIST_BUTTON: {
        lv_obj_t *lbl = lua_lvgl_find_child_by_class(obj, &lv_label_class);
        if (!lbl) {
            lbl = lv_label_create(obj);
            lv_obj_center(lbl);
        }
        lv_label_set_text(lbl, text);
        break;
    }
    case LUA_LVGL_OBJ_CHECKBOX:
        lv_checkbox_set_text(obj, text);
        break;
    case LUA_LVGL_OBJ_DROPDOWN:
        lv_dropdown_set_text(obj, text);
        break;
    case LUA_LVGL_OBJ_TEXTAREA:
        lv_textarea_set_text(obj, text);
        break;
    default:
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl set_text does not support this object type");
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

bool lua_lvgl_copy_text_locked(const char *src, char *small, size_t small_sz, char **out_heap)
{
    const char *text = src ? src : "";
    size_t len = strlen(text);

    *out_heap = NULL;
    if (len < small_sz) {
        memcpy(small, text, len + 1);
        return true;
    }
    char *heap = (char *)malloc(len + 1);
    if (!heap) {
        return false;
    }
    memcpy(heap, text, len + 1);
    *out_heap = heap;
    return true;
}

int lua_lvgl_push_copied_text(lua_State *L, bool ok, const char *small, char *heap)
{
    if (!ok) {
        free(heap);
        return luaL_error(L, "lvgl text allocation failed");
    }
    lua_pushstring(L, heap ? heap : small);
    free(heap);
    return 1;
}

int lua_lvgl_get_text(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_obj_type_t type;
    esp_err_t err = lua_lvgl_lock(L);
    lv_obj_t *obj;
    const char *obj_error = NULL;
    char buf[256] = {0};
    char *heap = NULL;
    bool copy_ok = true;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }
    switch (type) {
    case LUA_LVGL_OBJ_LABEL:
    case LUA_LVGL_OBJ_LIST_TEXT:
        copy_ok = lua_lvgl_copy_text_locked(lv_label_get_text(obj), buf, sizeof(buf), &heap);
        break;
    case LUA_LVGL_OBJ_BUTTON:
    case LUA_LVGL_OBJ_LIST_BUTTON: {
        lv_obj_t *lbl = lua_lvgl_find_child_by_class(obj, &lv_label_class);
        copy_ok = lua_lvgl_copy_text_locked(lbl ? lv_label_get_text(lbl) : "", buf, sizeof(buf), &heap);
        break;
    }
    case LUA_LVGL_OBJ_CHECKBOX:
        copy_ok = lua_lvgl_copy_text_locked(lv_checkbox_get_text(obj), buf, sizeof(buf), &heap);
        break;
    case LUA_LVGL_OBJ_DROPDOWN:
        lv_dropdown_get_selected_str(obj, buf, sizeof(buf));
        break;
    case LUA_LVGL_OBJ_ROLLER:
        lv_roller_get_selected_str(obj, buf, sizeof(buf));
        break;
    case LUA_LVGL_OBJ_TEXTAREA:
        copy_ok = lua_lvgl_copy_text_locked(lv_textarea_get_text(obj), buf, sizeof(buf), &heap);
        break;
    default:
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl get_text does not support this object type");
    }
    lua_lvgl_unlock(L);
    return lua_lvgl_push_copied_text(L, copy_ok, buf, heap);
}

int lua_lvgl_label_set_long_mode(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *mode_str = luaL_checkstring(L, 2);
    lv_label_long_mode_t mode;
    lv_obj_t *obj;

    if (lua_lvgl_parse_label_long_mode(mode_str, &mode) != ESP_OK) {
        return luaL_error(L, "lvgl label long_mode must be wrap, dot, scroll, scroll_circular, or clip");
    }
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_LABEL);
    lv_label_set_long_mode(obj, mode);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_get_pos(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    int32_t x = lv_obj_get_x(obj);
    int32_t y = lv_obj_get_y(obj);

    lua_lvgl_unlock(L);
    lua_pushinteger(L, x);
    lua_pushinteger(L, y);
    return 2;
}

int lua_lvgl_get_size(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    int32_t w = lv_obj_get_width(obj);
    int32_t h = lv_obj_get_height(obj);

    lua_lvgl_unlock(L);
    lua_pushinteger(L, w);
    lua_pushinteger(L, h);
    return 2;
}

int lua_lvgl_is_valid(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    bool valid = false;
    const char *error = NULL;

    if (lua_lvgl_lock(L) == ESP_OK) {
        valid = lua_lvgl_validate_ud_locked(ud, NULL, &error) != NULL;
        lua_lvgl_unlock(L);
    }
    lua_pushboolean(L, valid);
    return 1;
}

int lua_lvgl_get_value(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_obj_type_t type;
    esp_err_t err = lua_lvgl_lock(L);
    lv_obj_t *obj;
    const char *obj_error = NULL;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }

    switch (type) {
    case LUA_LVGL_OBJ_BAR:
        lua_pushinteger(L, lv_bar_get_value(obj));
        break;
    case LUA_LVGL_OBJ_SLIDER:
        lua_pushinteger(L, lv_slider_get_value(obj));
        break;
    case LUA_LVGL_OBJ_ARC:
        lua_pushinteger(L, lv_arc_get_value(obj));
        break;
    case LUA_LVGL_OBJ_DROPDOWN:
        lua_pushinteger(L, (lua_Integer)lv_dropdown_get_selected(obj) + 1);
        break;
    case LUA_LVGL_OBJ_ROLLER:
        lua_pushinteger(L, (lua_Integer)lv_roller_get_selected(obj) + 1);
        break;
    case LUA_LVGL_OBJ_CHECKBOX:
    case LUA_LVGL_OBJ_SWITCH:
        lua_pushboolean(L, lv_obj_has_state(obj, LV_STATE_CHECKED));
        break;
    case LUA_LVGL_OBJ_SPINBOX:
        lua_pushinteger(L, lv_spinbox_get_value(obj));
        break;
    default:
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl get_value does not support this object type");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_set_value(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    bool is_bool = lua_isboolean(L, 2) != 0;
    bool bval = is_bool ? (lua_toboolean(L, 2) != 0) : false;
    lua_Integer ival = 0;
    bool has_int = false;
    if (!is_bool) {
        ival = luaL_checkinteger(L, 2);
        has_int = true;
    }
    bool anim = lua_toboolean(L, 3);
    lua_lvgl_obj_type_t type;
    esp_err_t err = lua_lvgl_lock(L);
    lv_obj_t *obj;
    const char *obj_error = NULL;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }

    switch (type) {
    case LUA_LVGL_OBJ_BAR:
        if (!has_int) {
            lua_lvgl_unlock(L);
            return luaL_argerror(L, 2, "integer expected");
        }
        lv_bar_set_value(obj, (int32_t)ival, anim ? LV_ANIM_ON : LV_ANIM_OFF);
        break;
    case LUA_LVGL_OBJ_SLIDER:
        if (!has_int) {
            lua_lvgl_unlock(L);
            return luaL_argerror(L, 2, "integer expected");
        }
        lv_slider_set_value(obj, (int32_t)ival, anim ? LV_ANIM_ON : LV_ANIM_OFF);
        break;
    case LUA_LVGL_OBJ_ARC:
        if (!has_int) {
            lua_lvgl_unlock(L);
            return luaL_argerror(L, 2, "integer expected");
        }
        lv_arc_set_value(obj, (int32_t)ival);
        break;
    case LUA_LVGL_OBJ_DROPDOWN:
        if (!has_int || ival < 1) {
            lua_lvgl_unlock(L);
            return luaL_argerror(L, 2, "1-based positive integer expected");
        }
        lv_dropdown_set_selected(obj, (uint32_t)(ival - 1));
        break;
    case LUA_LVGL_OBJ_ROLLER:
        if (!has_int || ival < 1) {
            lua_lvgl_unlock(L);
            return luaL_argerror(L, 2, "1-based positive integer expected");
        }
        lv_roller_set_selected(obj, (uint32_t)(ival - 1), anim ? LV_ANIM_ON : LV_ANIM_OFF);
        break;
    case LUA_LVGL_OBJ_CHECKBOX:
    case LUA_LVGL_OBJ_SWITCH: {
        bool checked = is_bool ? bval : (ival != 0);
        if (checked) {
            lv_obj_add_state(obj, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(obj, LV_STATE_CHECKED);
        }
        break;
    }
    case LUA_LVGL_OBJ_SPINBOX:
        if (!has_int) {
            lua_lvgl_unlock(L);
            return luaL_argerror(L, 2, "integer expected");
        }
        lv_spinbox_set_value(obj, (int32_t)ival);
        break;
    default:
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl set_value does not support this object type");
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_start_value(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t val = (int32_t)luaL_checkinteger(L, 2);
    bool anim = lua_toboolean(L, 3);
    lua_lvgl_obj_type_t type;
    esp_err_t err = lua_lvgl_lock(L);
    lv_obj_t *obj;
    const char *obj_error = NULL;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }
    if (type == LUA_LVGL_OBJ_BAR) {
        lv_bar_set_start_value(obj, val, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    } else if (type == LUA_LVGL_OBJ_SLIDER) {
        lv_slider_set_start_value(obj, val, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    } else {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl set_start_value requires a bar or slider object");
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_get_start_value(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_obj_type_t type;
    esp_err_t err = lua_lvgl_lock(L);
    lv_obj_t *obj;
    const char *obj_error = NULL;
    int32_t val = 0;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }
    if (type == LUA_LVGL_OBJ_BAR) {
        val = lv_bar_get_start_value(obj);
    } else if (type == LUA_LVGL_OBJ_SLIDER) {
        val = lv_slider_get_left_value(obj);
    } else {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl get_start_value requires a bar or slider object");
    }
    lua_lvgl_unlock(L);
    lua_pushinteger(L, val);
    return 1;
}

int lua_lvgl_set_range(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int min_value = (int)luaL_checkinteger(L, 2);
    int max_value = (int)luaL_checkinteger(L, 3);
    lua_lvgl_obj_type_t type;
    esp_err_t err;
    lv_obj_t *obj;
    const char *obj_error = NULL;

    luaL_argcheck(L, max_value > min_value, 3, "max must be greater than min");
    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }

    switch (type) {
    case LUA_LVGL_OBJ_BAR:
        lv_bar_set_range(obj, min_value, max_value);
        break;
    case LUA_LVGL_OBJ_SLIDER:
        lv_slider_set_range(obj, min_value, max_value);
        break;
    case LUA_LVGL_OBJ_ARC:
        lv_arc_set_range(obj, min_value, max_value);
        break;
    case LUA_LVGL_OBJ_SCALE:
        lv_scale_set_range(obj, min_value, max_value);
        break;
    case LUA_LVGL_OBJ_SPINBOX:
        lv_spinbox_set_range(obj, min_value, max_value);
        break;
    default:
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl set_range does not support this object type");
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_pos(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int x = (int)luaL_checkinteger(L, 2);
    int y = (int)luaL_checkinteger(L, 3);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    lv_obj_set_pos(obj, x, y);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_size(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t w = lua_lvgl_parse_coord(L, 2, "width", false);
    int32_t h = lua_lvgl_parse_coord(L, 3, "height", false);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    lv_obj_set_size(obj, w, h);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_width(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t w = lua_lvgl_parse_coord(L, 2, "width", false);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    lv_obj_set_width(obj, w);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_height(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t h = lua_lvgl_parse_coord(L, 2, "height", false);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    lv_obj_set_height(obj, h);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_dropdown_roller_set_options(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    char *options = lua_lvgl_build_options_string_arg(L, 2);
    lv_roller_mode_t mode = LV_ROLLER_MODE_NORMAL;
    bool has_mode = !lua_isnoneornil(L, 3);
    lua_lvgl_obj_type_t type;
    esp_err_t err;
    lv_obj_t *obj;
    const char *obj_error = NULL;

    if (has_mode && lua_lvgl_parse_roller_mode(luaL_checkstring(L, 3), &mode) != ESP_OK) {
        free(options);
        return luaL_error(L, "lvgl roller mode must be normal or infinite");
    }
    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        free(options);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        free(options);
        return luaL_error(L, "%s", obj_error);
    }
    if (type == LUA_LVGL_OBJ_DROPDOWN) {
        lv_dropdown_set_options(obj, options);
    } else if (type == LUA_LVGL_OBJ_ROLLER) {
        lv_roller_set_options(obj, options, mode);
    } else {
        lua_lvgl_unlock(L);
        free(options);
        return luaL_error(L, "lvgl set_options requires a dropdown or roller object");
    }
    free(options);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_arc_set_angles(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t start = (int32_t)luaL_checkinteger(L, 2);
    int32_t end = (int32_t)luaL_checkinteger(L, 3);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ARC);

    lv_arc_set_angles(obj, start, end);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_arc_set_bg_angles(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t start = (int32_t)luaL_checkinteger(L, 2);
    int32_t end = (int32_t)luaL_checkinteger(L, 3);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ARC);

    lv_arc_set_bg_angles(obj, start, end);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_arc_set_rotation(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t rotation = (int32_t)luaL_checkinteger(L, 2);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ARC);

    lv_arc_set_rotation(obj, rotation);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_textarea_add_text(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TEXTAREA);

    lv_textarea_add_text(obj, text);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_textarea_delete_char(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TEXTAREA);

    lv_textarea_delete_char(obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_textarea_set_cursor_pos(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t pos = (int32_t)luaL_checkinteger(L, 2);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TEXTAREA);

    lv_textarea_set_cursor_pos(obj, pos);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_textarea_set_placeholder(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TEXTAREA);

    lv_textarea_set_placeholder_text(obj, text);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_textarea_set_password_mode(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    bool enabled = lua_toboolean(L, 2) != 0;
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TEXTAREA);

    lv_textarea_set_password_mode(obj, enabled);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_textarea_get_password_mode(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TEXTAREA);
    bool enabled = lv_textarea_get_password_mode(obj);

    lua_lvgl_unlock(L);
    lua_pushboolean(L, enabled);
    return 1;
}
