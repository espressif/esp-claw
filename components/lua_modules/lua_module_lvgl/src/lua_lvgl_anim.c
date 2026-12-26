/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

typedef struct {
    lua_lvgl_state_t *state;
    uint32_t generation;
    int callback_ref;
} lua_lvgl_anim_ctx_t;

static void anim_exec_x(void *var, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void anim_exec_y(void *var, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)var, v);
}

static void anim_exec_width(void *var, int32_t v)
{
    lv_obj_set_width((lv_obj_t *)var, v);
}

static void anim_exec_height(void *var, int32_t v)
{
    lv_obj_set_height((lv_obj_t *)var, v);
}

static void anim_exec_opa(void *var, int32_t v)
{
    if (v < 0) {
        v = 0;
    } else if (v > 255) {
        v = 255;
    }
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void anim_exec_bg_opa(void *var, int32_t v)
{
    if (v < 0) {
        v = 0;
    } else if (v > 255) {
        v = 255;
    }
    lv_obj_set_style_bg_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void anim_exec_bar_value(void *var, int32_t v)
{
    lv_bar_set_value((lv_obj_t *)var, v, LV_ANIM_OFF);
}

static void anim_exec_slider_value(void *var, int32_t v)
{
    lv_slider_set_value((lv_obj_t *)var, v, LV_ANIM_OFF);
}

static void anim_exec_arc_value(void *var, int32_t v)
{
    lv_arc_set_value((lv_obj_t *)var, v);
}

static void anim_exec_image_rotation(void *var, int32_t v)
{
    int32_t angle = v % 3600;
    if (angle < 0) {
        angle += 3600;
    }
    lv_image_set_rotation((lv_obj_t *)var, angle);
}

static void anim_exec_image_scale(void *var, int32_t v)
{
    lv_image_set_scale((lv_obj_t *)var, (uint32_t)(v < 1 ? 1 : v));
}

static void anim_exec_scroll_x(void *var, int32_t v)
{
    lv_obj_scroll_to_x((lv_obj_t *)var, v, LV_ANIM_OFF);
}

static void anim_exec_scroll_y(void *var, int32_t v)
{
    lv_obj_scroll_to_y((lv_obj_t *)var, v, LV_ANIM_OFF);
}

static void anim_exec_translate_x(void *var, int32_t v)
{
    lv_obj_set_style_translate_x((lv_obj_t *)var, v, 0);
}

static void anim_exec_translate_y(void *var, int32_t v)
{
    lv_obj_set_style_translate_y((lv_obj_t *)var, v, 0);
}

static void anim_exec_transform_scale(void *var, int32_t v)
{
    int32_t s = v < 1 ? 1 : v;
    lv_obj_set_style_transform_scale_x((lv_obj_t *)var, s, 0);
    lv_obj_set_style_transform_scale_y((lv_obj_t *)var, s, 0);
}

static void anim_exec_transform_rotation(void *var, int32_t v)
{
    lv_obj_set_style_transform_rotation((lv_obj_t *)var, v, 0);
}

typedef enum {
    ANIM_PROP_X,
    ANIM_PROP_Y,
    ANIM_PROP_WIDTH,
    ANIM_PROP_HEIGHT,
    ANIM_PROP_OPA,
    ANIM_PROP_BG_OPA,
    ANIM_PROP_VALUE,
    ANIM_PROP_IMAGE_ROTATION,
    ANIM_PROP_IMAGE_SCALE,
    ANIM_PROP_SCROLL_X,
    ANIM_PROP_SCROLL_Y,
    ANIM_PROP_TRANSLATE_X,
    ANIM_PROP_TRANSLATE_Y,
    ANIM_PROP_TRANSFORM_SCALE,
    ANIM_PROP_TRANSFORM_ROTATION,
} lua_lvgl_anim_prop_t;

static bool parse_anim_prop(const char *name, lua_lvgl_anim_prop_t *out)
{
    static const struct {
        const char *name;
        lua_lvgl_anim_prop_t prop;
    } s_props[] = {
        {"x", ANIM_PROP_X},
        {"y", ANIM_PROP_Y},
        {"width", ANIM_PROP_WIDTH},
        {"height", ANIM_PROP_HEIGHT},
        {"opa", ANIM_PROP_OPA},
        {"bg_opa", ANIM_PROP_BG_OPA},
        {"value", ANIM_PROP_VALUE},
        {"image_rotation", ANIM_PROP_IMAGE_ROTATION},
        {"image_scale", ANIM_PROP_IMAGE_SCALE},
        {"scroll_x", ANIM_PROP_SCROLL_X},
        {"scroll_y", ANIM_PROP_SCROLL_Y},
        {"translate_x", ANIM_PROP_TRANSLATE_X},
        {"translate_y", ANIM_PROP_TRANSLATE_Y},
        {"transform_scale", ANIM_PROP_TRANSFORM_SCALE},
        {"transform_rotation", ANIM_PROP_TRANSFORM_ROTATION},
    };
    for (size_t i = 0; i < sizeof(s_props) / sizeof(s_props[0]); i++) {
        if (strcmp(name, s_props[i].name) == 0) {
            *out = s_props[i].prop;
            return true;
        }
    }
    return false;
}

lv_anim_path_cb_t lua_lvgl_parse_easing(const char *name, bool *ok)
{
    static const struct {
        const char *name;
        lv_anim_path_cb_t cb;
    } s_easings[] = {
        {"linear", lv_anim_path_linear},
        {"ease_in", lv_anim_path_ease_in},
        {"ease_out", lv_anim_path_ease_out},
        {"ease_in_out", lv_anim_path_ease_in_out},
        {"overshoot", lv_anim_path_overshoot},
        {"bounce", lv_anim_path_bounce},
    };
    if (!name) {
        *ok = true;
        return lv_anim_path_ease_out;
    }
    for (size_t i = 0; i < sizeof(s_easings) / sizeof(s_easings[0]); i++) {
        if (strcmp(name, s_easings[i].name) == 0) {
            *ok = true;
            return s_easings[i].cb;
        }
    }
    *ok = false;
    return NULL;
}

static lv_anim_exec_xcb_t resolve_exec_cb(lua_lvgl_anim_prop_t prop, lua_lvgl_obj_type_t type, int32_t *out_current, lv_obj_t *obj, const char **out_err)
{
    switch (prop) {
    case ANIM_PROP_X:
        if (out_current) {
            *out_current = lv_obj_get_x(obj);
        }
        return anim_exec_x;
    case ANIM_PROP_Y:
        if (out_current) {
            *out_current = lv_obj_get_y(obj);
        }
        return anim_exec_y;
    case ANIM_PROP_WIDTH:
        if (out_current) {
            *out_current = lv_obj_get_width(obj);
        }
        return anim_exec_width;
    case ANIM_PROP_HEIGHT:
        if (out_current) {
            *out_current = lv_obj_get_height(obj);
        }
        return anim_exec_height;
    case ANIM_PROP_OPA:
        if (out_current) {
            *out_current = lv_obj_get_style_opa(obj, LV_PART_MAIN);
        }
        return anim_exec_opa;
    case ANIM_PROP_BG_OPA:
        if (out_current) {
            *out_current = lv_obj_get_style_bg_opa(obj, LV_PART_MAIN);
        }
        return anim_exec_bg_opa;
    case ANIM_PROP_VALUE:
        if (type == LUA_LVGL_OBJ_BAR) {
            if (out_current) {
                *out_current = lv_bar_get_value(obj);
            }
            return anim_exec_bar_value;
        }
        if (type == LUA_LVGL_OBJ_SLIDER) {
            if (out_current) {
                *out_current = lv_slider_get_value(obj);
            }
            return anim_exec_slider_value;
        }
        if (type == LUA_LVGL_OBJ_ARC) {
            if (out_current) {
                *out_current = lv_arc_get_value(obj);
            }
            return anim_exec_arc_value;
        }
        *out_err = "lvgl animate prop 'value' requires bar, slider, or arc";
        return NULL;
    case ANIM_PROP_IMAGE_ROTATION:
        if (type != LUA_LVGL_OBJ_IMAGE) {
            *out_err = "lvgl animate prop 'image_rotation' requires an image object";
            return NULL;
        }
        if (out_current) {
            *out_current = lv_image_get_rotation(obj);
        }
        return anim_exec_image_rotation;
    case ANIM_PROP_IMAGE_SCALE:
        if (type != LUA_LVGL_OBJ_IMAGE) {
            *out_err = "lvgl animate prop 'image_scale' requires an image object";
            return NULL;
        }
        if (out_current) {
            *out_current = lv_image_get_scale(obj);
        }
        return anim_exec_image_scale;
    case ANIM_PROP_SCROLL_X:
        if (out_current) {
            *out_current = lv_obj_get_scroll_x(obj);
        }
        return anim_exec_scroll_x;
    case ANIM_PROP_SCROLL_Y:
        if (out_current) {
            *out_current = lv_obj_get_scroll_y(obj);
        }
        return anim_exec_scroll_y;
    case ANIM_PROP_TRANSLATE_X:
        if (out_current) {
            *out_current = lv_obj_get_style_translate_x(obj, LV_PART_MAIN);
        }
        return anim_exec_translate_x;
    case ANIM_PROP_TRANSLATE_Y:
        if (out_current) {
            *out_current = lv_obj_get_style_translate_y(obj, LV_PART_MAIN);
        }
        return anim_exec_translate_y;
    case ANIM_PROP_TRANSFORM_SCALE:
        if (out_current) {
            *out_current = lv_obj_get_style_transform_scale_x(obj, LV_PART_MAIN);
        }
        return anim_exec_transform_scale;
    case ANIM_PROP_TRANSFORM_ROTATION:
        if (out_current) {
            *out_current = lv_obj_get_style_transform_rotation(obj, LV_PART_MAIN);
        }
        return anim_exec_transform_rotation;
    }
    *out_err = "lvgl animate prop is invalid";
    return NULL;
}

static void anim_completed_cb(lv_anim_t *a)
{
    lua_lvgl_anim_ctx_t *ctx = (lua_lvgl_anim_ctx_t *)lv_anim_get_user_data(a);

    if (!ctx || ctx->callback_ref == LUA_NOREF) {
        return;
    }
    lua_lvgl_state_t *lv = ctx->state;
    if (lv && lv->runtime_initialized && ctx->generation == lv->generation) {
        lua_lvgl_queue_oneshot_callback_locked(lv, ctx->callback_ref, "anim_complete");
        ctx->callback_ref = LUA_NOREF;
    }
}

static void anim_deleted_cb(lv_anim_t *a)
{
    lua_lvgl_anim_ctx_t *ctx = (lua_lvgl_anim_ctx_t *)lv_anim_get_user_data(a);

    if (!ctx) {
        return;
    }
    if (ctx->callback_ref != LUA_NOREF && ctx->state) {
        lua_lvgl_queue_pending_unref_locked(ctx->state, ctx->callback_ref);
        ctx->callback_ref = LUA_NOREF;
    }
    free(ctx);
}

int lua_lvgl_obj_animate(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    static const char *const anim_fields[] = {
        "prop", "from", "to", "duration", "delay", "easing",
        "repeat_count", "repeat_delay", "reverse_duration", "reverse_delay", "on_complete", NULL,
    };
    lua_lvgl_anim_prop_t prop;
    bool has_from = false;
    int32_t from = 0;
    int32_t to = 0;
    int32_t duration = 0;
    int32_t delay = 0;
    int32_t repeat_count = 1;
    int32_t repeat_delay = 0;
    int32_t reverse_duration = 0;
    int32_t reverse_delay = 0;
    bool easing_ok = false;
    lv_anim_path_cb_t path_cb;
    int callback_ref = LUA_NOREF;
    lua_lvgl_anim_ctx_t *ctx = NULL;

    luaL_checktype(L, 2, LUA_TTABLE);
    lua_lvgl_check_opt_fields(L, 2, "animate", LUA_LVGL_OPT_FIELDS(anim_fields));

    const char *prop_name = lua_lvgl_get_opt_string_field(L, 2, "prop");
    if (!prop_name || !parse_anim_prop(prop_name, &prop)) {
        return luaL_error(L, "lvgl animate requires a valid 'prop'");
    }
    if (!lua_lvgl_has_field(L, 2, "to")) {
        return luaL_error(L, "lvgl animate requires 'to'");
    }
    to = (int32_t)lua_lvgl_get_opt_int_field(L, 2, "to", 0);
    if (!lua_lvgl_has_field(L, 2, "duration")) {
        return luaL_error(L, "lvgl animate requires 'duration'");
    }
    duration = (int32_t)lua_lvgl_get_opt_int_field(L, 2, "duration", 0);
    if (duration <= 0) {
        return luaL_error(L, "lvgl animate 'duration' must be positive");
    }
    if (lua_lvgl_has_field(L, 2, "from")) {
        has_from = true;
        from = (int32_t)lua_lvgl_get_opt_int_field(L, 2, "from", 0);
    }
    delay = (int32_t)lua_lvgl_get_opt_int_field(L, 2, "delay", 0);
    if (delay < 0) {
        return luaL_error(L, "lvgl animate 'delay' must be non-negative");
    }
    repeat_count = (int32_t)lua_lvgl_get_opt_int_field(L, 2, "repeat_count", 1);
    if (repeat_count == 0 || repeat_count < -1) {
        return luaL_error(L, "lvgl animate 'repeat_count' must be positive or -1");
    }
    repeat_delay = (int32_t)lua_lvgl_get_opt_int_field(L, 2, "repeat_delay", 0);
    reverse_duration = (int32_t)lua_lvgl_get_opt_int_field(L, 2, "reverse_duration", 0);
    reverse_delay = (int32_t)lua_lvgl_get_opt_int_field(L, 2, "reverse_delay", 0);
    if (repeat_delay < 0 || reverse_duration < 0 || reverse_delay < 0) {
        return luaL_error(L, "lvgl animate delays and reverse_duration must be non-negative");
    }
    path_cb = lua_lvgl_parse_easing(lua_lvgl_get_opt_string_field(L, 2, "easing"), &easing_ok);
    if (!easing_ok) {
        return luaL_error(L, "lvgl animate 'easing' is invalid");
    }

    lua_getfield(L, 2, "on_complete");
    if (!lua_isnil(L, -1)) {
        if (!lua_isfunction(L, -1)) {
            lua_pop(L, 1);
            return luaL_error(L, "lvgl animate 'on_complete' must be a function");
        }
        callback_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        ctx = (lua_lvgl_anim_ctx_t *)calloc(1, sizeof(*ctx));
        if (!ctx) {
            luaL_unref(L, LUA_REGISTRYINDEX, callback_ref);
            return luaL_error(L, "lvgl animate allocation failed");
        }
        ctx->callback_ref = callback_ref;
    } else {
        lua_pop(L, 1);
    }

    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        if (callback_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, callback_ref);
        }
        free(ctx);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_obj_type_t type = LUA_LVGL_OBJ_GENERIC;
    const char *obj_error = NULL;
    lv_obj_t *obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        if (callback_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, callback_ref);
        }
        free(ctx);
        return luaL_error(L, "%s", obj_error);
    }

    int32_t current_val = 0;
    lv_anim_exec_xcb_t exec_cb = resolve_exec_cb(prop, type, &current_val, obj, &obj_error);
    if (!exec_cb) {
        lua_lvgl_unlock(L);
        if (callback_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, callback_ref);
        }
        free(ctx);
        return luaL_error(L, "%s", obj_error);
    }

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, exec_cb);
    lv_anim_set_values(&a, has_from ? from : current_val, to);
    lv_anim_set_duration(&a, (uint32_t)duration);
    if (delay > 0) {
        lv_anim_set_delay(&a, (uint32_t)delay);
    }
    lv_anim_set_path_cb(&a, path_cb);
    lv_anim_set_repeat_count(&a, repeat_count < 0 ? LV_ANIM_REPEAT_INFINITE : (uint32_t)repeat_count);
    if (repeat_delay > 0) {
        lv_anim_set_repeat_delay(&a, (uint32_t)repeat_delay);
    }
    if (reverse_duration > 0) {
        lv_anim_set_reverse_duration(&a, (uint32_t)reverse_duration);
        if (reverse_delay > 0) {
            lv_anim_set_reverse_delay(&a, (uint32_t)reverse_delay);
        }
    }
    if (ctx) {
        lua_lvgl_state_t *lv = lua_lvgl_state(L);
        ctx->state = lv;
        ctx->generation = lv->generation;
        lv_anim_set_user_data(&a, ctx);
        lv_anim_set_completed_cb(&a, anim_completed_cb);
        lv_anim_set_deleted_cb(&a, anim_deleted_cb);
    }

    if (!lv_anim_start(&a)) {
        if (ctx) {
            lua_lvgl_queue_pending_unref_locked(lua_lvgl_state(L), ctx->callback_ref);
            free(ctx);
        }
        lua_lvgl_pending_unref_t *pending = lua_lvgl_take_pending_unrefs_locked(lua_lvgl_state(L));
        lua_lvgl_unlock(L);
        lua_lvgl_unref_pending_list(L, pending);
        return luaL_error(L, "lvgl animation start failed");
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_obj_stop_anim(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    bool has_prop = !lua_isnoneornil(L, 2);
    lua_lvgl_anim_prop_t prop = ANIM_PROP_X;
    lv_obj_t *obj;

    if (has_prop) {
        const char *prop_name = luaL_checkstring(L, 2);
        if (!parse_anim_prop(prop_name, &prop)) {
            return luaL_error(L, "lvgl unknown animation prop '%s'", prop_name);
        }
    }

    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_obj_type_t type = LUA_LVGL_OBJ_GENERIC;
    const char *obj_error = NULL;
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_error);
    }
    lv_anim_exec_xcb_t exec_cb = NULL;
    if (has_prop) {
        exec_cb = resolve_exec_cb(prop, type, NULL, obj, &obj_error);
        if (!exec_cb) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "%s", obj_error);
        }
    }
    lv_anim_delete(obj, exec_cb);
    lua_lvgl_pending_unref_t *pending = lua_lvgl_take_pending_unrefs_locked(lua_lvgl_state(L));
    lua_lvgl_unlock(L);
    lua_lvgl_unref_pending_list(L, pending);
    lua_pushboolean(L, 1);
    return 1;
}
