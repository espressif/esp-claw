/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

static int lua_lvgl_screen(lua_State *L)
{
    esp_err_t err = lua_lvgl_lock(L);
    lv_obj_t *screen;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!lua_lvgl_state(L)->runtime_initialized) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    screen = lv_screen_active();
    if (!lua_lvgl_push_obj_ex(L, screen, LUA_LVGL_OBJ_SCREEN, false)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

static int lua_lvgl_create_screen(lua_State *L)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_state_lock(lv);
    lv_obj_t *screen;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!lv->runtime_initialized) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    screen = lv_obj_create(NULL);
    lua_lvgl_apply_default_font_locked(lv, screen);
    if (!lua_lvgl_push_obj(L, screen, LUA_LVGL_OBJ_SCREEN)) {
        lv_obj_delete(screen);
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

static bool parse_screen_load_anim(const char *name, lv_screen_load_anim_t *out)
{
    static const lua_lvgl_enum_entry_t s_anims[] = {
        {"none", LV_SCR_LOAD_ANIM_NONE},
        {"over_left", LV_SCR_LOAD_ANIM_OVER_LEFT},
        {"over_right", LV_SCR_LOAD_ANIM_OVER_RIGHT},
        {"over_top", LV_SCR_LOAD_ANIM_OVER_TOP},
        {"over_bottom", LV_SCR_LOAD_ANIM_OVER_BOTTOM},
        {"move_left", LV_SCR_LOAD_ANIM_MOVE_LEFT},
        {"move_right", LV_SCR_LOAD_ANIM_MOVE_RIGHT},
        {"move_top", LV_SCR_LOAD_ANIM_MOVE_TOP},
        {"move_bottom", LV_SCR_LOAD_ANIM_MOVE_BOTTOM},
        {"fade_in", LV_SCR_LOAD_ANIM_FADE_IN},
        {"fade_out", LV_SCR_LOAD_ANIM_FADE_OUT},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_anims, name, out, true, LV_SCR_LOAD_ANIM_NONE);
    return err == ESP_OK;
}

static int lua_lvgl_layer_top(lua_State *L)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_state_lock(lv);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!lv->runtime_initialized) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    if (!lv->top_layer || !lv_obj_is_valid(lv->top_layer)) {
        lv_obj_t *layer = lv_obj_create(lv_layer_top());
        if (!layer) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "lvgl layer_top allocation failed");
        }
        lv_obj_remove_style_all(layer);
        lv_obj_set_size(layer, LV_PCT(100), LV_PCT(100));
        lv_obj_set_pos(layer, 0, 0);
        lv_obj_set_style_bg_opa(layer, LV_OPA_TRANSP, 0);
        lv_obj_clear_flag(layer, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lua_lvgl_apply_default_font_locked(lv, layer);
        lv->top_layer = layer;
    }
    if (!lua_lvgl_push_obj_ex(L, lv->top_layer, LUA_LVGL_OBJ_CONTAINER, true)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_screen_load(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    bool has_anim = !lua_isnoneornil(L, 2);
    lv_screen_load_anim_t anim_type = LV_SCR_LOAD_ANIM_NONE;
    int duration_ms = 250;
    int delay_ms = 0;
    bool auto_del = false;

    if (has_anim) {
        static const char *const fields[] = {"type", "duration", "delay", "auto_del", NULL};
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_lvgl_check_opt_fields(L, 2, "screen.load", LUA_LVGL_OPT_FIELDS(fields));
        if (!parse_screen_load_anim(lua_lvgl_get_opt_string_field(L, 2, "type"), &anim_type)) {
            return luaL_error(L, "lvgl screen.load animation 'type' is invalid");
        }
        duration_ms = lua_lvgl_get_opt_int_field(L, 2, "duration", duration_ms);
        delay_ms = lua_lvgl_get_opt_int_field(L, 2, "delay", delay_ms);
        auto_del = lua_lvgl_get_opt_bool_field(L, 2, "auto_del", false);
        luaL_argcheck(L, duration_ms >= 0, 2, "duration must be non-negative");
        luaL_argcheck(L, delay_ms >= 0, 2, "delay must be non-negative");
    }

    lv_obj_t *screen = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_SCREEN);
    esp_err_t err = ESP_OK;
    if (has_anim) {
        if (!display_service_session_is_valid(lua_lvgl_state(L)->display_session)) {
            lua_lvgl_unlock(L);
            return lua_lvgl_error_esp(L, "load screen", ESP_ERR_INVALID_STATE);
        }
        if (auto_del && screen == lv_screen_active()) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "lvgl screen.load cannot use auto_del on the active screen");
        }
        lv_screen_load_anim(screen, anim_type, (uint32_t)duration_ms, (uint32_t)delay_ms, auto_del);
    } else {
        err = display_service_session_load_screen_locked(lua_lvgl_state(L)->display_session, screen);
    }

    lua_lvgl_unlock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "load screen", err);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static void cleanup_widget_ext(void *ext, lua_lvgl_ext_free_fn ext_free)
{
    if (!ext) {
        return;
    }
    if (ext_free) {
        ext_free(ext);
    } else {
        free(ext);
    }
}

int lua_lvgl_finish_widget_create_ex(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type,
                                     lua_lvgl_common_opts_t *common, void *ext, lua_lvgl_ext_free_fn ext_free)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    lua_lvgl_obj_ud_t *created_ud = lua_lvgl_push_obj(L, obj, type);
    const char *style_err = NULL;

    if (!created_ud) {
        lv_obj_delete(obj);
        lua_lvgl_unlock(L);
        cleanup_widget_ext(ext, ext_free);
        lua_lvgl_free_common_opts(L, common);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    if (ext) {
        lua_lvgl_record_set_ext(created_ud->record, ext, ext_free);
    }
    lua_lvgl_apply_common_opts_locked(lv, created_ud->record, common, &style_err);
    lua_lvgl_free_style_list(&common->styles);
    if (style_err) {
        lv_obj_delete(obj);
        lua_lvgl_unlock(L);
        lua_lvgl_free_event_bindings(L, common->event_bindings);
        common->event_bindings = NULL;
        return luaL_error(L, "%s", style_err);
    }
    return 1;
}

int lua_lvgl_finish_widget_create(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type, lua_lvgl_common_opts_t *common)
{
    return lua_lvgl_finish_widget_create_ex(L, obj, type, common, NULL, NULL);
}

int lua_lvgl_finish_widget_create_unlock(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type,
                                         lua_lvgl_common_opts_t *common, void *ext, lua_lvgl_ext_free_fn ext_free)
{
    int ret = lua_lvgl_finish_widget_create_ex(L, obj, type, common, ext, ext_free);

    lua_lvgl_unlock(L);
    return ret;
}

lv_obj_t *lua_lvgl_lock_create_widget(lua_State *L, lua_lvgl_obj_ud_t *parent_ud, lv_obj_t *(*create_fn)(lv_obj_t *),
                                      const char *name, lua_lvgl_common_opts_t *common, void *on_fail_ptr,
                                      lua_lvgl_ext_free_fn on_fail_free)
{
    esp_err_t err = lua_lvgl_lock(L);
    const char *obj_error = NULL;
    lv_obj_t *parent = NULL;

    if (err != ESP_OK) {
        cleanup_widget_ext(on_fail_ptr, on_fail_free);
        lua_lvgl_free_common_opts(L, common);
        lua_lvgl_error_esp(L, "lock", err);
        return NULL;
    }
    if (parent_ud) {
        parent = lua_lvgl_validate_ud_locked(parent_ud, NULL, &obj_error);
        if (!parent) {
            lua_lvgl_unlock(L);
            cleanup_widget_ext(on_fail_ptr, on_fail_free);
            lua_lvgl_free_common_opts(L, common);
            luaL_error(L, "%s", obj_error);
            return NULL;
        }
    } else if (!lua_lvgl_state(L)->runtime_initialized) {
        lua_lvgl_unlock(L);
        cleanup_widget_ext(on_fail_ptr, on_fail_free);
        lua_lvgl_free_common_opts(L, common);
        luaL_error(L, "lvgl runtime is not initialized");
        return NULL;
    }
    lv_obj_t *obj = create_fn(parent);
    if (!obj) {
        lua_lvgl_unlock(L);
        cleanup_widget_ext(on_fail_ptr, on_fail_free);
        lua_lvgl_free_common_opts(L, common);
        luaL_error(L, "lvgl %s create failed", name);
        return NULL;
    }
    return obj;
}

static int lua_lvgl_object(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {NULL};

    lua_lvgl_parse_common_opts(L, 2, "object", fields, &common);
    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_obj_create, "object", &common, NULL, NULL);
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_GENERIC, &common, NULL, NULL);
}

static int lua_lvgl_container(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {NULL};

    lua_lvgl_parse_common_opts(L, 2, "container", fields, &common);
    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_obj_create, "container", &common, NULL, NULL);
    /* Containers start unstyled, non-scrollable, and non-clickable layout wrappers. */
    lv_obj_remove_style_all(obj);
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_CONTAINER, &common, NULL, NULL);
}

static int lua_lvgl_label(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"text", "long_mode", NULL};
    const char *text = NULL;
    bool has_long_mode = false;
    lv_label_long_mode_t long_mode = LV_LABEL_LONG_MODE_WRAP;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "label", fields);
    if (has_opts) {
        text = lua_lvgl_get_opt_string_field(L, 2, "text");
        if (lua_lvgl_has_field(L, 2, "long_mode")) {
            has_long_mode = true;
            if (lua_lvgl_parse_label_long_mode(lua_lvgl_get_opt_string_field(L, 2, "long_mode"), &long_mode) != ESP_OK) {
                return luaL_error(L, "lvgl label long_mode must be wrap, dot, scroll, scroll_circular, or clip");
            }
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_label_create, "label", &common, NULL, NULL);
    if (text) {
        lv_label_set_text(obj, text);
    }
    if (has_long_mode) {
        lv_label_set_long_mode(obj, long_mode);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_LABEL, &common, NULL, NULL);
}

static int lua_lvgl_button(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"text", "unstyled", NULL};
    const char *text = NULL;
    bool unstyled = false;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "button", fields);
    if (has_opts) {
        text = lua_lvgl_get_opt_string_field(L, 2, "text");
        unstyled = lua_lvgl_get_opt_bool_field(L, 2, "unstyled", false);
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_button_create, "button", &common, NULL, NULL);
    if (unstyled) {
        lv_obj_remove_style_all(obj);
        lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    }
    if (text) {
        lv_obj_t *lbl = lv_label_create(obj);
        lv_label_set_text(lbl, text);
        lv_obj_center(lbl);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_BUTTON, &common, NULL, NULL);
}

static int create_bar_or_slider(lua_State *L, bool is_slider)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"min", "max", "value", "start_value", "mode", NULL};
    int min_val = 0;
    int max_val = 100;
    int val = 0;
    bool has_start = false;
    int start_val = 0;
    bool has_mode = false;
    lv_bar_mode_t mode = LV_BAR_MODE_NORMAL;

    bool has_opts = lua_lvgl_begin_opts(L, 2, is_slider ? "slider" : "bar", fields);
    if (has_opts) {
        min_val = lua_lvgl_get_opt_int_field(L, 2, "min", 0);
        max_val = lua_lvgl_get_opt_int_field(L, 2, "max", 100);
        if (max_val <= min_val) {
            return luaL_error(L, "lvgl option 'max' must be greater than 'min'");
        }
        val = lua_lvgl_get_opt_int_field(L, 2, "value", min_val);
        if (lua_lvgl_has_field(L, 2, "start_value")) {
            has_start = true;
            start_val = lua_lvgl_get_opt_int_field(L, 2, "start_value", min_val);
        }
        if (lua_lvgl_has_field(L, 2, "mode")) {
            has_mode = true;
            if (lua_lvgl_parse_bar_mode(lua_lvgl_get_opt_string_field(L, 2, "mode"), &mode) != ESP_OK) {
                return luaL_error(L, "lvgl mode must be normal, symmetrical, or range");
            }
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, is_slider ? lv_slider_create : lv_bar_create,
                                                is_slider ? "slider" : "bar", &common, NULL, NULL);
    if (is_slider) {
        if (has_mode) {
            lv_slider_set_mode(obj, (lv_slider_mode_t)mode);
        }
        lv_slider_set_range(obj, min_val, max_val);
        lv_slider_set_value(obj, val, LV_ANIM_OFF);
        if (has_start) {
            lv_slider_set_start_value(obj, start_val, LV_ANIM_OFF);
        }
    } else {
        if (has_mode) {
            lv_bar_set_mode(obj, mode);
        }
        lv_bar_set_range(obj, min_val, max_val);
        lv_bar_set_value(obj, val, LV_ANIM_OFF);
        if (has_start) {
            lv_bar_set_start_value(obj, start_val, LV_ANIM_OFF);
        }
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, is_slider ? LUA_LVGL_OBJ_SLIDER : LUA_LVGL_OBJ_BAR,
                                                &common, NULL, NULL);
}

static int lua_lvgl_bar(lua_State *L)
{
    return create_bar_or_slider(L, false);
}

static int lua_lvgl_slider(lua_State *L)
{
    return create_bar_or_slider(L, true);
}

static int lua_lvgl_arc(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {
        "min", "max", "value", "start_angle", "end_angle", "bg_start_angle", "bg_end_angle", "rotation", "mode", NULL,
    };
    int min_val = 0, max_val = 100, val = 0;
    bool has_angles = false, has_bg_angles = false, has_rot = false, has_mode = false;
    int start_a = 135, end_a = 45, bg_start_a = 135, bg_end_a = 45, rot = 0;
    lv_arc_mode_t mode = LV_ARC_MODE_NORMAL;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "arc", fields);
    if (has_opts) {
        min_val = lua_lvgl_get_opt_int_field(L, 2, "min", 0);
        max_val = lua_lvgl_get_opt_int_field(L, 2, "max", 100);
        if (max_val <= min_val) {
            return luaL_error(L, "lvgl option 'max' must be greater than 'min'");
        }
        val = lua_lvgl_get_opt_int_field(L, 2, "value", min_val);
        if (lua_lvgl_has_field(L, 2, "start_angle") || lua_lvgl_has_field(L, 2, "end_angle")) {
            has_angles = true;
            start_a = lua_lvgl_get_opt_int_field(L, 2, "start_angle", 135);
            end_a = lua_lvgl_get_opt_int_field(L, 2, "end_angle", 45);
        }
        if (lua_lvgl_has_field(L, 2, "bg_start_angle") || lua_lvgl_has_field(L, 2, "bg_end_angle")) {
            has_bg_angles = true;
            bg_start_a = lua_lvgl_get_opt_int_field(L, 2, "bg_start_angle", 135);
            bg_end_a = lua_lvgl_get_opt_int_field(L, 2, "bg_end_angle", 45);
        }
        if (lua_lvgl_has_field(L, 2, "rotation")) {
            has_rot = true;
            rot = lua_lvgl_get_opt_int_field(L, 2, "rotation", 0);
        }
        if (lua_lvgl_has_field(L, 2, "mode")) {
            has_mode = true;
            if (lua_lvgl_parse_arc_mode(lua_lvgl_get_opt_string_field(L, 2, "mode"), &mode) != ESP_OK) {
                return luaL_error(L, "lvgl arc mode must be normal, symmetrical, or reverse");
            }
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_arc_create, "arc", &common, NULL, NULL);
    if (has_mode) {
        lv_arc_set_mode(obj, mode);
    }
    lv_arc_set_range(obj, min_val, max_val);
    lv_arc_set_value(obj, val);
    if (has_angles) {
        lv_arc_set_angles(obj, start_a, end_a);
    }
    if (has_bg_angles) {
        lv_arc_set_bg_angles(obj, bg_start_a, bg_end_a);
    }
    if (has_rot) {
        lv_arc_set_rotation(obj, rot);
    }

    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_ARC, &common, NULL, NULL);
}

#define LUA_LVGL_QRCODE_MAX_BYTES 2048
#define LUA_LVGL_QRCODE_MIN_SIZE  32
#define LUA_LVGL_QRCODE_MAX_SIZE  1024

static int lua_lvgl_qrcode(lua_State *L)
{
#if LV_USE_QRCODE
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"data", "size", "dark_color", "light_color", "quiet_zone", NULL};
    int size = LV_DPI_DEF;
    lv_color_t dark_color = lv_color_black();
    lv_color_t light_color = lv_color_white();
    bool quiet_zone = true;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "qrcode", fields);
    if (!has_opts || !lua_lvgl_has_field(L, 2, "data")) {
        return luaL_error(L, "lvgl qrcode requires opts.data");
    }
    lua_getfield(L, 2, "data");
    if (lua_type(L, -1) != LUA_TSTRING) {
        lua_pop(L, 1);
        return luaL_error(L, "lvgl option 'data' must be a string");
    }
    size_t length = 0;
    const char *data = lua_tolstring(L, -1, &length);
    lua_pop(L, 1);
    if (length == 0 || length > LUA_LVGL_QRCODE_MAX_BYTES) {
        return luaL_error(L, "lvgl qrcode data length must be in [1, %d]", LUA_LVGL_QRCODE_MAX_BYTES);
    }
    if (lua_lvgl_has_field(L, 2, "size")) {
        size = lua_lvgl_get_opt_int_field(L, 2, "size", LV_DPI_DEF);
        if (size < LUA_LVGL_QRCODE_MIN_SIZE || size > LUA_LVGL_QRCODE_MAX_SIZE) {
            return luaL_error(L, "lvgl qrcode size must be in [%d, %d]", LUA_LVGL_QRCODE_MIN_SIZE, LUA_LVGL_QRCODE_MAX_SIZE);
        }
    }
    lua_getfield(L, 2, "dark_color");
    if (!lua_isnil(L, -1)) {
        if (lua_lvgl_parse_color(L, -1, &dark_color) != ESP_OK) {
            lua_pop(L, 1);
            return luaL_error(L, "lvgl qrcode dark_color is invalid");
        }
    }
    lua_pop(L, 1);
    lua_getfield(L, 2, "light_color");
    if (!lua_isnil(L, -1)) {
        if (lua_lvgl_parse_color(L, -1, &light_color) != ESP_OK) {
            lua_pop(L, 1);
            return luaL_error(L, "lvgl qrcode light_color is invalid");
        }
    }
    lua_pop(L, 1);
    quiet_zone = lua_lvgl_get_opt_bool_field(L, 2, "quiet_zone", true);
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_qrcode_create, "qrcode", &common, NULL, NULL);
    const lv_draw_buf_t *buf = lv_canvas_get_draw_buf(obj);
    /* Avoid reallocating the default buffer when the requested size already matches LV_DPI_DEF. */
    if (!buf || buf->header.w != size) {
        lv_qrcode_set_size(obj, size);
        buf = lv_canvas_get_draw_buf(obj);
    }
    lv_qrcode_set_dark_color(obj, dark_color);
    lv_qrcode_set_light_color(obj, light_color);
    lv_qrcode_set_quiet_zone(obj, quiet_zone);
    if (!buf || buf->header.w != size || lv_qrcode_update(obj, data, (uint32_t)length) != LV_RESULT_OK) {
        lv_obj_delete(obj);
        lua_lvgl_unlock(L);
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "lvgl qrcode cannot render data at this size");
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_QRCODE, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl qrcode is not enabled in firmware");
#endif
}

int lua_lvgl_qrcode_set_data(lua_State *L)
{
#if LV_USE_QRCODE
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    if (lua_type(L, 2) != LUA_TSTRING) {
        return luaL_error(L, "lvgl qrcode data must be a string");
    }
    size_t length = 0;
    const char *data = lua_tolstring(L, 2, &length);
    if (length == 0 || length > LUA_LVGL_QRCODE_MAX_BYTES) {
        return luaL_error(L, "lvgl qrcode data length must be in [1, %d]", LUA_LVGL_QRCODE_MAX_BYTES);
    }
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_QRCODE);
    lv_result_t res = lv_qrcode_update(obj, data, (uint32_t)length);
    lua_lvgl_unlock(L);
    if (res != LV_RESULT_OK) {
        return luaL_error(L, "lvgl qrcode cannot render data at this size");
    }
    lua_pushboolean(L, 1);
    return 1;
#else
    return luaL_error(L, "lvgl qrcode is not enabled in firmware");
#endif
}

static int lua_lvgl_spinner(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"anim_ms", "arc_sweep", NULL};
    bool has_anim = false, has_sweep = false;
    int anim_ms = 1000, arc_sweep = 60;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "spinner", fields);
    if (has_opts) {
        if (lua_lvgl_has_field(L, 2, "anim_ms")) {
            has_anim = true;
            anim_ms = lua_lvgl_get_opt_int_field(L, 2, "anim_ms", 1000);
            if (anim_ms <= 0) {
                return luaL_error(L, "lvgl option 'anim_ms' must be positive");
            }
        }
        if (lua_lvgl_has_field(L, 2, "arc_sweep")) {
            has_sweep = true;
            arc_sweep = lua_lvgl_get_opt_int_field(L, 2, "arc_sweep", 60);
            if (arc_sweep <= 0 || arc_sweep > 360) {
                return luaL_error(L, "lvgl option 'arc_sweep' must be in [1, 360]");
            }
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_spinner_create, "spinner", &common, NULL, NULL);
    if (has_anim) {
        lv_spinner_set_anim_duration(obj, (uint32_t)anim_ms);
    }
    if (has_sweep) {
        lv_spinner_set_arc_sweep(obj, (uint32_t)arc_sweep);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_SPINNER, &common, NULL, NULL);
}

static int lua_lvgl_checkbox(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"text", "checked", NULL};
    const char *text = NULL;
    bool checked = false;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "checkbox", fields);
    if (has_opts) {
        text = lua_lvgl_get_opt_string_field(L, 2, "text");
        checked = lua_lvgl_get_opt_bool_field(L, 2, "checked", false);
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_checkbox_create, "checkbox", &common, NULL, NULL);
    if (text) {
        lv_checkbox_set_text(obj, text);
    }
    if (checked) {
        lv_obj_add_state(obj, LV_STATE_CHECKED);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_CHECKBOX, &common, NULL, NULL);
}

static int lua_lvgl_switch(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"checked", NULL};
    bool checked = false;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "switch", fields);
    if (has_opts) {
        checked = lua_lvgl_get_opt_bool_field(L, 2, "checked", false);
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_switch_create, "switch", &common, NULL, NULL);
    if (checked) {
        lv_obj_add_state(obj, LV_STATE_CHECKED);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_SWITCH, &common, NULL, NULL);
}

typedef struct {
    char *symbol;
} lua_lvgl_dropdown_ext_t;

static void dropdown_ext_free(void *ext)
{
    lua_lvgl_dropdown_ext_t *dd = (lua_lvgl_dropdown_ext_t *)ext;

    if (!dd) {
        return;
    }
    free(dd->symbol);
    dd->symbol = NULL;
    free(dd);
}

static int lua_lvgl_dropdown(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"text", "options", "selected", "dir", "symbol", NULL};
    const char *text = NULL;
    const char *symbol = NULL;
    char *options = NULL;
    lua_lvgl_dropdown_ext_t *dd_ext = NULL;
    bool has_sel = false, has_dir = false, has_sym = false;
    int selected = 1;
    lv_dir_t dir = LV_DIR_BOTTOM;
    char err_buf[160] = {0};

    bool has_opts = lua_lvgl_begin_opts(L, 2, "dropdown", fields);
    if (has_opts) {
        text = lua_lvgl_get_opt_string_field(L, 2, "text");
        if (lua_lvgl_has_field(L, 2, "selected")) {
            has_sel = true;
            selected = lua_lvgl_get_opt_int_field(L, 2, "selected", 1);
            if (selected < 1) {
                return luaL_error(L, "lvgl dropdown selected must be 1-based and positive");
            }
        }
        if (lua_lvgl_has_field(L, 2, "dir")) {
            has_dir = true;
            if (lua_lvgl_parse_dir(lua_lvgl_get_opt_string_field(L, 2, "dir"), &dir) != ESP_OK) {
                return luaL_error(L, "lvgl dropdown dir is invalid");
            }
        }
        if (lua_lvgl_has_field(L, 2, "symbol")) {
            has_sym = true;
            symbol = lua_lvgl_get_opt_string_field(L, 2, "symbol");
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (common.has_opts && lua_lvgl_has_field(L, 2, "options")) {
        if (!lua_lvgl_build_options_string_safe(L, 2, "options", &options, err_buf, sizeof(err_buf))) {
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "%s", err_buf);
        }
    }
    if (has_sym && symbol) {
        dd_ext = calloc(1, sizeof(*dd_ext));
        size_t len = strlen(symbol);
        char *sym_copy = dd_ext ? malloc(len + 1) : NULL;
        if (!dd_ext || !sym_copy) {
            free(sym_copy);
            free(dd_ext);
            free(options);
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl dropdown symbol allocation failed");
        }
        memcpy(sym_copy, symbol, len + 1);
        dd_ext->symbol = sym_copy;
    }

    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        dropdown_ext_free(dd_ext);
        free(options);
        lua_lvgl_free_common_opts(L, &common);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    const char *obj_error = NULL;
    lv_obj_t *parent = lua_lvgl_validate_ud_locked(parent_ud, NULL, &obj_error);
    if (!parent) {
        lua_lvgl_unlock(L);
        dropdown_ext_free(dd_ext);
        free(options);
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "%s", obj_error);
    }
    lv_obj_t *obj = lv_dropdown_create(parent);
    if (!obj) {
        lua_lvgl_unlock(L);
        dropdown_ext_free(dd_ext);
        free(options);
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "lvgl dropdown create failed");
    }
    if (options) {
        lv_dropdown_set_options(obj, options);
        free(options);
    }
    if (text) {
        lv_dropdown_set_text(obj, text);
    }
    if (has_sel) {
        lv_dropdown_set_selected(obj, (uint32_t)(selected - 1));
    }
    if (has_dir) {
        lv_dropdown_set_dir(obj, dir);
    }
    if (dd_ext) {
        lv_dropdown_set_symbol(obj, dd_ext->symbol);
    }
    int ret = lua_lvgl_finish_widget_create_ex(L, obj, LUA_LVGL_OBJ_DROPDOWN, &common,
                                               dd_ext, dd_ext ? dropdown_ext_free : NULL);
    lua_lvgl_unlock(L);
    return ret;
}

static int lua_lvgl_roller(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"options", "mode", "selected", "visible_rows", NULL};
    char *options = NULL;
    lv_roller_mode_t mode = LV_ROLLER_MODE_NORMAL;
    bool has_sel = false, has_rows = false;
    int selected = 1, visible_rows = 3;
    char err_buf[160] = {0};

    bool has_opts = lua_lvgl_begin_opts(L, 2, "roller", fields);
    if (has_opts) {
        if (lua_lvgl_has_field(L, 2, "mode") &&
                lua_lvgl_parse_roller_mode(lua_lvgl_get_opt_string_field(L, 2, "mode"), &mode) != ESP_OK) {
            return luaL_error(L, "lvgl roller mode must be normal or infinite");
        }
        if (lua_lvgl_has_field(L, 2, "selected")) {
            has_sel = true;
            selected = lua_lvgl_get_opt_int_field(L, 2, "selected", 1);
            if (selected < 1) {
                return luaL_error(L, "lvgl roller selected must be 1-based and positive");
            }
        }
        if (lua_lvgl_has_field(L, 2, "visible_rows")) {
            has_rows = true;
            visible_rows = lua_lvgl_get_opt_int_field(L, 2, "visible_rows", 3);
            if (visible_rows <= 0) {
                return luaL_error(L, "lvgl option 'visible_rows' must be positive");
            }
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (common.has_opts && lua_lvgl_has_field(L, 2, "options")) {
        if (!lua_lvgl_build_options_string_safe(L, 2, "options", &options, err_buf, sizeof(err_buf))) {
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "%s", err_buf);
        }
    }

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_roller_create, "roller", &common, options, NULL);
    if (options) {
        lv_roller_set_options(obj, options, mode);
        free(options);
    }
    if (has_sel) {
        lv_roller_set_selected(obj, (uint32_t)(selected - 1), LV_ANIM_OFF);
    }
    if (has_rows) {
        lv_roller_set_visible_row_count(obj, (uint32_t)visible_rows);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_ROLLER, &common, NULL, NULL);
}

static int lua_lvgl_keyboard(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"mode", "popovers", "textarea", NULL};
    bool has_mode = false, has_popovers = false, popovers = true;
    lv_keyboard_mode_t mode = LV_KEYBOARD_MODE_TEXT_LOWER;
    lua_lvgl_obj_ud_t *textarea_ud = NULL;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "keyboard", fields);
    if (has_opts) {
        if (lua_lvgl_has_field(L, 2, "mode")) {
            has_mode = true;
            if (lua_lvgl_parse_keyboard_mode(lua_lvgl_get_opt_string_field(L, 2, "mode"), &mode) != ESP_OK) {
                return luaL_error(L, "lvgl keyboard mode is invalid");
            }
        }
        if (lua_lvgl_has_field(L, 2, "popovers")) {
            has_popovers = true;
            popovers = lua_lvgl_get_opt_bool_field(L, 2, "popovers", true);
        }
        lua_getfield(L, 2, "textarea");
        if (!lua_isnil(L, -1)) {
            textarea_ud = lua_lvgl_test_ud(L, -1);
            if (!textarea_ud) {
                lua_pop(L, 1);
                return luaL_error(L, "lvgl keyboard textarea must be a textarea object");
            }
        }
        lua_pop(L, 1);
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    esp_err_t err = lua_lvgl_lock(L);
    const char *obj_error = NULL;
    if (err != ESP_OK) {
        lua_lvgl_free_common_opts(L, &common);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lv_obj_t *parent = lua_lvgl_validate_ud_locked(parent_ud, NULL, &obj_error);
    if (!parent) {
        lua_lvgl_unlock(L);
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "%s", obj_error);
    }
    lv_obj_t *textarea = NULL;
    if (textarea_ud) {
        lua_lvgl_obj_type_t ta_type;
        const char *ta_err = NULL;
        textarea = lua_lvgl_validate_ud_locked(textarea_ud, &ta_type, &ta_err);
        if (!textarea || ta_type != LUA_LVGL_OBJ_TEXTAREA) {
            lua_lvgl_unlock(L);
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl keyboard textarea must be a textarea object");
        }
    }
    lv_obj_t *obj = lv_keyboard_create(parent);
    if (!obj) {
        lua_lvgl_unlock(L);
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "lvgl keyboard create failed");
    }
    if (has_mode) {
        lv_keyboard_set_mode(obj, mode);
    }
    if (has_popovers) {
        lv_keyboard_set_popovers(obj, popovers);
    }
    if (textarea) {
        lv_keyboard_set_textarea(obj, textarea);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_KEYBOARD, &common, NULL, NULL);
}

int lua_lvgl_keyboard_set_textarea(lua_State *L)
{
    lua_lvgl_obj_ud_t *kb_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_obj_ud_t *ta_ud = NULL;
    if (!lua_isnoneornil(L, 2)) {
        ta_ud = lua_lvgl_test_ud(L, 2);
        if (!ta_ud) {
            return luaL_argerror(L, 2, "expected a textarea object or nil");
        }
    }
    lv_obj_t *kb = lua_lvgl_lock_object(L, kb_ud, LUA_LVGL_OBJ_KEYBOARD);
    lv_obj_t *ta = NULL;
    if (ta_ud) {
        lua_lvgl_obj_type_t ta_type;
        const char *ta_err = NULL;
        ta = lua_lvgl_validate_ud_locked(ta_ud, &ta_type, &ta_err);
        if (!ta || ta_type != LUA_LVGL_OBJ_TEXTAREA) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "%s", ta ? "lvgl keyboard textarea must be a textarea object" : ta_err);
        }
    }
    lv_keyboard_set_textarea(kb, ta);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_keyboard_set_mode(lua_State *L)
{
    lua_lvgl_obj_ud_t *kb_ud = lua_lvgl_check_ud(L, 1);
    lv_keyboard_mode_t mode;
    if (lua_lvgl_parse_keyboard_mode(luaL_checkstring(L, 2), &mode) != ESP_OK) {
        return luaL_error(L, "lvgl keyboard mode is invalid");
    }
    lv_obj_t *kb = lua_lvgl_lock_object(L, kb_ud, LUA_LVGL_OBJ_KEYBOARD);
    lv_keyboard_set_mode(kb, mode);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_lvgl_textarea(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"text", "placeholder", "one_line", "password", "max_length", "accepted_chars", NULL};
    const char *text = NULL, *placeholder = NULL, *accepted = NULL;
    bool has_one_line = false, one_line = false, has_pw = false, pw = false, has_max = false;
    int max_len = 0;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "textarea", fields);
    if (has_opts) {
        text = lua_lvgl_get_opt_string_field(L, 2, "text");
        placeholder = lua_lvgl_get_opt_string_field(L, 2, "placeholder");
        accepted = lua_lvgl_get_opt_string_field(L, 2, "accepted_chars");
        if (lua_lvgl_has_field(L, 2, "one_line")) {
            has_one_line = true;
            one_line = lua_lvgl_get_opt_bool_field(L, 2, "one_line", false);
        }
        if (lua_lvgl_has_field(L, 2, "password")) {
            has_pw = true;
            pw = lua_lvgl_get_opt_bool_field(L, 2, "password", false);
        }
        if (lua_lvgl_has_field(L, 2, "max_length")) {
            has_max = true;
            max_len = lua_lvgl_get_opt_int_field(L, 2, "max_length", 0);
            if (max_len < 0) {
                return luaL_error(L, "lvgl option 'max_length' must be non-negative");
            }
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_textarea_create, "textarea", &common, NULL, NULL);
    if (text) {
        lv_textarea_set_text(obj, text);
    }
    if (placeholder) {
        lv_textarea_set_placeholder_text(obj, placeholder);
    }
    if (has_one_line) {
        lv_textarea_set_one_line(obj, one_line);
    }
    if (has_pw) {
        lv_textarea_set_password_mode(obj, pw);
    }
    if (has_max) {
        lv_textarea_set_max_length(obj, (uint32_t)max_len);
    }
    if (accepted) {
        lv_textarea_set_accepted_chars(obj, accepted);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_TEXTAREA, &common, NULL, NULL);
}

static int lua_lvgl_image(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"src", "rotation", "scale", "pivot", "inner_align", "antialias", NULL};
    const char *src = NULL;
    bool has_rot = false, has_scale = false, has_pivot = false, has_ia = false, has_aa = false, aa = true;
    int32_t rot = 0, scale = 256, px = 0, py = 0;
    lv_image_align_t ia = LV_IMAGE_ALIGN_DEFAULT;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "image", fields);
    if (has_opts) {
        src = lua_lvgl_get_opt_string_field(L, 2, "src");
        if (lua_lvgl_has_field(L, 2, "rotation")) {
            has_rot = true;
            lua_Integer r = lua_lvgl_get_opt_int_field(L, 2, "rotation", 0) % 3600;
            rot = (int32_t)(r < 0 ? r + 3600 : r);
        }
        if (lua_lvgl_has_field(L, 2, "scale")) {
            has_scale = true;
            scale = lua_lvgl_get_opt_int_field(L, 2, "scale", 256);
            if (scale <= 0 || scale > UINT16_MAX) {
                return luaL_error(L, "lvgl image scale must be in [1, 65535]");
            }
        }
        if (lua_lvgl_has_field(L, 2, "inner_align")) {
            has_ia = true;
            if (lua_lvgl_parse_image_align(lua_lvgl_get_opt_string_field(L, 2, "inner_align"), &ia) != ESP_OK) {
                return luaL_error(L, "lvgl image inner_align is invalid");
            }
        }
        if (lua_lvgl_has_field(L, 2, "antialias")) {
            has_aa = true;
            aa = lua_lvgl_get_opt_bool_field(L, 2, "antialias", true);
        }
        lua_getfield(L, 2, "pivot");
        if (!lua_isnil(L, -1)) {
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                return luaL_error(L, "lvgl image pivot must be {x, y}");
            }
            has_pivot = true;
            px = lua_lvgl_get_opt_int_field(L, -1, "x", 0);
            py = lua_lvgl_get_opt_int_field(L, -1, "y", 0);
        }
        lua_pop(L, 1);
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_image_create, "image", &common, NULL, NULL);
    if (src) {
        lv_image_set_src(obj, src);
    }
    if (has_rot) {
        lv_image_set_rotation(obj, rot);
    }
    if (has_scale) {
        lv_image_set_scale(obj, (uint32_t)scale);
    }
    if (has_pivot) {
        lv_image_set_pivot(obj, px, py);
    }
    if (has_ia) {
        lv_image_set_inner_align(obj, ia);
    }
    if (has_aa) {
        lv_image_set_antialias(obj, aa);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_IMAGE, &common, NULL, NULL);
}

static int lua_lvgl_line(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"points", "y_invert", NULL};
    lv_point_precise_t *points = NULL;
    uint32_t count = 0;
    bool y_invert = false;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "line", fields);
    if (!has_opts || !lua_lvgl_has_field(L, 2, "points")) {
        return luaL_error(L, "lvgl line requires opts.points");
    }
    y_invert = lua_lvgl_get_opt_bool_field(L, 2, "y_invert", false);
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    char err_buf[160] = {0};
    if (!lua_lvgl_build_line_points_safe(L, 2, &points, &count, err_buf, sizeof(err_buf))) {
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "%s", err_buf);
    }
    lua_lvgl_ext_free_fn ext_free = NULL;
    void *ext = lua_lvgl_line_create_ext(points, count, &ext_free);
    if (!ext) {
        free(points);
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "lvgl line ext allocation failed");
    }

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_line_create, "line", &common, ext, ext_free);
    lv_line_set_points(obj, points, count);
    lv_line_set_y_invert(obj, y_invert);
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_LINE, &common, ext, ext_free);
}

const luaL_Reg lua_lvgl_core_widget_funcs[] = {
    {"screen", lua_lvgl_screen},
    {"create_screen", lua_lvgl_create_screen},
    {"layer_top", lua_lvgl_layer_top},
    {"object", lua_lvgl_object},
    {"container", lua_lvgl_container},
    {"label", lua_lvgl_label},
    {"button", lua_lvgl_button},
    {"bar", lua_lvgl_bar},
    {"slider", lua_lvgl_slider},
    {"arc", lua_lvgl_arc},
    {"qrcode", lua_lvgl_qrcode},
    {"spinner", lua_lvgl_spinner},
    {"checkbox", lua_lvgl_checkbox},
    {"switch", lua_lvgl_switch},
    {"dropdown", lua_lvgl_dropdown},
    {"roller", lua_lvgl_roller},
    {"keyboard", lua_lvgl_keyboard},
    {"textarea", lua_lvgl_textarea},
    {"image", lua_lvgl_image},
    {"line", lua_lvgl_line},
    {NULL, NULL},
};
