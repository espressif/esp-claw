/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

static const char *TAG = "lua_lvgl_eaf";

typedef struct {
    void *data;
    size_t size;
} lua_lvgl_eaf_ext_t;

static void eaf_ext_free(void *ext)
{
    lua_lvgl_eaf_ext_t *eaf = (lua_lvgl_eaf_ext_t *)ext;

    if (!eaf) {
        return;
    }
    free(eaf->data);
    eaf->data = NULL;
    free(eaf);
}

static void *lua_lvgl_eaf_copy_src_data(lua_State *L, int index, size_t *out_len)
{
    size_t len = 0;
    luaL_checktype(L, index, LUA_TSTRING);
    const char *data = lua_tolstring(L, index, &len);
    void *copy;

    luaL_argcheck(L, len > 0, index, "src_data must not be empty");
    copy = malloc(len);
    if (!copy) {
        ESP_LOGE(TAG, "eaf src_data allocation failed: %u bytes", (unsigned)len);
        luaL_error(L, "lvgl eaf src_data allocation failed");
    }
    memcpy(copy, data, len);
    *out_len = len;
    return copy;
}

#define LUA_LVGL_EAF_METHOD_BEGIN() \
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1); \
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_EAF)

static int lua_lvgl_eaf(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const eaf_fields[] = {"src", "src_data", "loop_count", "loop_enabled", "frame_delay", NULL};
    const char *src = NULL;
    void *src_data_copy = NULL;
    size_t src_data_size = 0;
    bool has_loop_count = false;
    int loop_count = -1;
    bool has_loop_enabled = false;
    bool loop_enabled = true;
    bool has_frame_delay = false;
    int frame_delay = 100;

    const char *src_raw = NULL;
    bool has_opts = lua_lvgl_begin_opts(L, 2, "eaf", eaf_fields);
    if (has_opts) {
        src = lua_lvgl_get_opt_string_field(L, 2, "src");
        has_loop_count = lua_lvgl_has_field(L, 2, "loop_count");
        loop_count = lua_lvgl_get_opt_int_field(L, 2, "loop_count", -1);
        has_loop_enabled = lua_lvgl_has_field(L, 2, "loop_enabled");
        loop_enabled = lua_lvgl_get_opt_bool_field(L, 2, "loop_enabled", true);
        has_frame_delay = lua_lvgl_has_field(L, 2, "frame_delay");
        frame_delay = lua_lvgl_get_opt_int_field(L, 2, "frame_delay", 100);
        if (has_frame_delay && frame_delay <= 0) {
            return luaL_error(L, "frame_delay must be positive");
        }
        lua_getfield(L, 2, "src_data");
        if (!lua_isnil(L, -1)) {
            if (lua_type(L, -1) != LUA_TSTRING) {
                lua_pop(L, 1);
                return luaL_error(L, "lvgl eaf src_data must be a string");
            }
            src_raw = lua_tolstring(L, -1, &src_data_size);
            if (src_data_size == 0) {
                lua_pop(L, 1);
                return luaL_error(L, "src_data must not be empty");
            }
        }
        lua_pop(L, 1);
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    lua_lvgl_eaf_ext_t *eaf_ext = NULL;
    if (src_raw) {
        src_data_copy = malloc(src_data_size);
        eaf_ext = calloc(1, sizeof(*eaf_ext));
        if (!src_data_copy || !eaf_ext) {
            free(src_data_copy);
            free(eaf_ext);
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl eaf src_data allocation failed");
        }
        memcpy(src_data_copy, src_raw, src_data_size);
        eaf_ext->data = src_data_copy;
        eaf_ext->size = src_data_size;
    }

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_eaf_create, "eaf",
                                                &common, eaf_ext, eaf_ext ? eaf_ext_free : NULL);

    if (src_data_copy) {
        lv_eaf_set_src_data(obj, src_data_copy, src_data_size);
    } else if (src) {
        lv_eaf_set_src(obj, src);
    }
    if (lv_eaf_is_loaded(obj)) {
        if (has_loop_count) {
            lv_eaf_set_loop_count(obj, loop_count);
        }
        if (has_loop_enabled) {
            lv_eaf_set_loop_enabled(obj, loop_enabled);
        }
        if (has_frame_delay) {
            lv_eaf_set_frame_delay(obj, (uint32_t)frame_delay);
        }
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_EAF, &common,
                                                eaf_ext, eaf_ext ? eaf_ext_free : NULL);
}

int lua_lvgl_eaf_set_src(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    luaL_checktype(L, 2, LUA_TSTRING);
    const char *src = lua_tostring(L, 2);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_EAF);

    /* Switch LVGL to the new source before freeing any old embedded buffer. */
    lv_eaf_set_src(obj, src);
    lua_lvgl_record_set_ext(ud->record, NULL, NULL);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_eaf_set_src_data(lua_State *L)
{
    size_t len = 0;
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    void *copy = lua_lvgl_eaf_copy_src_data(L, 2, &len);
    lua_lvgl_eaf_ext_t *eaf = calloc(1, sizeof(*eaf));

    if (!eaf) {
        free(copy);
        return luaL_error(L, "lvgl eaf src_data allocation failed");
    }
    eaf->data = copy;
    eaf->size = len;

    esp_err_t err = lua_lvgl_lock(L);
    lv_obj_t *obj;
    const char *obj_error = NULL;
    lua_lvgl_obj_type_t type = LUA_LVGL_OBJ_GENERIC;

    if (err != ESP_OK) {
        eaf_ext_free(eaf);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_error);
    if (!obj || type != LUA_LVGL_OBJ_EAF) {
        lua_lvgl_unlock(L);
        eaf_ext_free(eaf);
        return luaL_error(L, "%s", obj ? "lvgl widget type mismatch" : obj_error);
    }
    lv_eaf_set_src_data(obj, copy, len);
    lua_lvgl_record_set_ext(ud->record, eaf, eaf_ext_free);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_eaf_restart(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_EAF, lv_eaf_restart);
}

int lua_lvgl_eaf_pause(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_EAF, lv_eaf_pause);
}

int lua_lvgl_eaf_resume(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_EAF, lv_eaf_resume);
}

int lua_lvgl_eaf_is_loaded(lua_State *L)
{
    LUA_LVGL_EAF_METHOD_BEGIN();
    bool loaded = lv_eaf_is_loaded(obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, loaded);
    return 1;
}

int lua_lvgl_eaf_get_loop_count(lua_State *L)
{
    LUA_LVGL_EAF_METHOD_BEGIN();
    int32_t value = lv_eaf_get_loop_count(obj);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, value);
    return 1;
}

int lua_lvgl_eaf_set_loop_count(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t count = (int32_t)luaL_checkinteger(L, 2);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_EAF);

    lv_eaf_set_loop_count(obj, count);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_eaf_get_total_frames(lua_State *L)
{
    LUA_LVGL_EAF_METHOD_BEGIN();
    int32_t value = lv_eaf_get_total_frames(obj);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, value);
    return 1;
}

int lua_lvgl_eaf_get_current_frame(lua_State *L)
{
    LUA_LVGL_EAF_METHOD_BEGIN();
    int32_t value = lv_eaf_get_current_frame(obj);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, value);
    return 1;
}

int lua_lvgl_eaf_set_frame_delay(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer delay = luaL_checkinteger(L, 2);
    luaL_argcheck(L, delay > 0, 2, "frame_delay must be positive");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_EAF);

    lv_eaf_set_frame_delay(obj, (uint32_t)delay);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_eaf_get_frame_delay(lua_State *L)
{
    LUA_LVGL_EAF_METHOD_BEGIN();
    uint32_t value = lv_eaf_get_frame_delay(obj);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, value);
    return 1;
}

int lua_lvgl_eaf_set_loop_enabled(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    bool enabled = lua_toboolean(L, 2) != 0;
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_EAF);

    lv_eaf_set_loop_enabled(obj, enabled);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_eaf_get_loop_enabled(lua_State *L)
{
    LUA_LVGL_EAF_METHOD_BEGIN();
    bool enabled = lv_eaf_get_loop_enabled(obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, enabled);
    return 1;
}

const luaL_Reg lua_lvgl_eaf_module_funcs[] = {
    {"eaf", lua_lvgl_eaf},
    {NULL, NULL},
};
