/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

typedef struct {
    char **items;
    size_t count;
} lua_lvgl_btnm_ext_t;

static void btnm_ext_free(void *ext)
{
    lua_lvgl_btnm_ext_t *b = (lua_lvgl_btnm_ext_t *)ext;
    if (!b) {
        return;
    }
    if (b->items) {
        for (size_t i = 0; i < b->count; i++) {
            free(b->items[i]);
        }
        free(b->items);
    }
    free(b);
}

static bool build_btnm_map_safe(lua_State *L, int index, lua_lvgl_btnm_ext_t **out_ext, char *err, size_t err_sz)
{
    *out_ext = NULL;
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl buttonmatrix map must be a table");
        return false;
    }
    size_t count = lua_rawlen(L, index);
    lua_lvgl_btnm_ext_t *ext = calloc(1, sizeof(*ext));
    if (!ext) {
        snprintf(err, err_sz, "lvgl buttonmatrix map allocation failed");
        return false;
    }
    ext->items = (char **)calloc(count + 1, sizeof(char *));
    if (!ext->items) {
        free(ext);
        snprintf(err, err_sz, "lvgl buttonmatrix map allocation failed");
        return false;
    }
    ext->count = count + 1;
    for (size_t i = 1; i <= count; i++) {
        lua_rawgeti(L, index, (lua_Integer)i);
        if (lua_type(L, -1) != LUA_TSTRING) {
            lua_pop(L, 1);
            btnm_ext_free(ext);
            snprintf(err, err_sz, "lvgl buttonmatrix map entries must be strings");
            return false;
        }
        const char *s = lua_tostring(L, -1);
        size_t len = strlen(s);
        ext->items[i - 1] = malloc(len + 1);
        if (!ext->items[i - 1]) {
            lua_pop(L, 1);
            btnm_ext_free(ext);
            snprintf(err, err_sz, "lvgl buttonmatrix map allocation failed");
            return false;
        }
        memcpy(ext->items[i - 1], s, len + 1);
        lua_pop(L, 1);
    }
    ext->items[count] = strdup("");
    if (!ext->items[count]) {
        btnm_ext_free(ext);
        snprintf(err, err_sz, "lvgl buttonmatrix map allocation failed");
        return false;
    }
    *out_ext = ext;
    return true;
}

static esp_err_t parse_imagebutton_state(const char *value, lv_imagebutton_state_t *out)
{
    static const lua_lvgl_enum_entry_t s_states[] = {
        {"released", LV_IMAGEBUTTON_STATE_RELEASED},
        {"pressed", LV_IMAGEBUTTON_STATE_PRESSED},
        {"disabled", LV_IMAGEBUTTON_STATE_DISABLED},
        {"checked_released", LV_IMAGEBUTTON_STATE_CHECKED_RELEASED},
        {"checked_pressed", LV_IMAGEBUTTON_STATE_CHECKED_PRESSED},
        {"checked_disabled", LV_IMAGEBUTTON_STATE_CHECKED_DISABLED},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_states, value, out, true, LV_IMAGEBUTTON_STATE_RELEASED);
    return err;
}

static esp_err_t parse_menu_header(const char *value, lv_menu_mode_header_t *out)
{
    static const lua_lvgl_enum_entry_t s_headers[] = {
        {"top_fixed", LV_MENU_HEADER_TOP_FIXED},
        {"top_unfixed", LV_MENU_HEADER_TOP_UNFIXED},
        {"bottom_fixed", LV_MENU_HEADER_BOTTOM_FIXED},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_headers, value, out, true, LV_MENU_HEADER_TOP_FIXED);
    return err;
}

/* --- Buttonmatrix --- */
static int lua_lvgl_buttonmatrix(lua_State *L)
{
#if LV_USE_BUTTONMATRIX
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"map", "one_checked", NULL};
    lua_lvgl_btnm_ext_t *ext = NULL;
    bool has_one_checked = false, one_checked = false;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "buttonmatrix", fields);
    if (has_opts && lua_lvgl_has_field(L, 2, "one_checked")) {
        has_one_checked = true;
        one_checked = lua_lvgl_get_opt_bool_field(L, 2, "one_checked", false);
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (common.has_opts && lua_lvgl_has_field(L, 2, "map")) {
        char err_buf[160] = {0};
        lua_getfield(L, 2, "map");
        bool ok = build_btnm_map_safe(L, -1, &ext, err_buf, sizeof(err_buf));
        lua_pop(L, 1);
        if (!ok) {
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "%s", err_buf);
        }
    }

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_buttonmatrix_create, "buttonmatrix",
                                                &common, ext, ext ? btnm_ext_free : NULL);
    if (ext) {
        lv_buttonmatrix_set_map(obj, (const char * const *)ext->items);
    }
    if (has_one_checked) {
        lv_buttonmatrix_set_one_checked(obj, one_checked);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_BUTTONMATRIX, &common,
                                                ext, ext ? btnm_ext_free : NULL);
#else
    return luaL_error(L, "lvgl buttonmatrix is not enabled in firmware");
#endif
}

int lua_lvgl_buttonmatrix_set_map(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_btnm_ext_t *ext = NULL;
    char err_buf[160] = {0};
    if (!build_btnm_map_safe(L, 2, &ext, err_buf, sizeof(err_buf))) {
        return luaL_error(L, "%s", err_buf);
    }
    esp_err_t err = lua_lvgl_lock(L);

    if (err != ESP_OK) {
        btnm_ext_free(ext);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_obj_type_t type;
    const char *obj_err = NULL;
    lv_obj_t *obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_err);
    if (!obj || type != LUA_LVGL_OBJ_BUTTONMATRIX) {
        lua_lvgl_unlock(L);
        btnm_ext_free(ext);
        return luaL_error(L, "%s", obj ? "lvgl widget type mismatch" : obj_err);
    }
    lv_buttonmatrix_set_map(obj, (const char * const *)ext->items);
    lua_lvgl_record_set_ext(ud->record, ext, btnm_ext_free);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

static void free_kb_map_slot(lua_lvgl_state_t *lv, size_t slot)
{
    if (lv->kb_map_items[slot]) {
        for (size_t i = 0; i < lv->kb_map_count[slot]; i++) {
            free(lv->kb_map_items[slot][i]);
        }
        free(lv->kb_map_items[slot]);
        lv->kb_map_items[slot] = NULL;
    }
    lv->kb_map_count[slot] = 0;
    if (lv->kb_map_ctrl[slot]) {
        free(lv->kb_map_ctrl[slot]);
        lv->kb_map_ctrl[slot] = NULL;
    }
}

#if LV_USE_KEYBOARD
static void sync_keyboards_for_mode_locked(const lua_lvgl_state_t *lv, lv_obj_t *exclude_obj,
                                           lv_keyboard_mode_t mode, const char *const *map,
                                           const lv_buttonmatrix_ctrl_t *ctrl)
{
    for (lua_lvgl_obj_record_t *rec = lv->records; rec != NULL; rec = rec->next) {
        if (rec->valid && rec->generation == lv->generation && rec->type == LUA_LVGL_OBJ_KEYBOARD &&
                rec->obj != NULL && rec->obj != exclude_obj && lv_obj_is_valid(rec->obj) &&
                lv_keyboard_get_mode(rec->obj) == mode) {
            lv_keyboard_set_map(rec->obj, mode, map, ctrl);
        }
    }
}
#endif

void lua_lvgl_release_kb_maps_locked(lua_lvgl_state_t *lv)
{
#if LV_USE_KEYBOARD
    static const char *const s_empty_kb_map[] = {""};
    static const lv_buttonmatrix_ctrl_t s_empty_kb_ctrl[] = {0};
    bool any = false;
    for (size_t i = 0; i < LUA_LVGL_KB_USER_MAP_COUNT; i++) {
        if (lv->kb_map_items[i]) {
            any = true;
            break;
        }
    }
    if (!any) {
        return;
    }

    // LVGL stores kb_map/kb_ctrl globally; repoint them to static data before freeing.
    bool repointed = false;
    lv_obj_t *live_kb = NULL;
    for (lua_lvgl_obj_record_t *rec = lv->records; rec != NULL; rec = rec->next) {
        if (rec->valid && rec->generation == lv->generation && rec->type == LUA_LVGL_OBJ_KEYBOARD &&
                rec->obj != NULL && lv_obj_is_valid(rec->obj)) {
            live_kb = rec->obj;
            break;
        }
    }
    if (live_kb) {
        for (size_t i = 0; i < LUA_LVGL_KB_USER_MAP_COUNT; i++) {
            if (lv->kb_map_items[i]) {
                lv_keyboard_mode_t mode = (lv_keyboard_mode_t)(LV_KEYBOARD_MODE_USER_1 + i);
                lv_keyboard_set_map(live_kb, mode, s_empty_kb_map, s_empty_kb_ctrl);
                sync_keyboards_for_mode_locked(lv, live_kb, mode, s_empty_kb_map, s_empty_kb_ctrl);
            }
        }
        repointed = true;
    } else {
        lv_obj_t *tmp_scr = lv_obj_create(NULL);
        if (tmp_scr) {
            lv_obj_t *tmp_kb = lv_keyboard_create(tmp_scr);
            if (tmp_kb) {
                for (size_t i = 0; i < LUA_LVGL_KB_USER_MAP_COUNT; i++) {
                    if (lv->kb_map_items[i]) {
                        lv_keyboard_mode_t mode = (lv_keyboard_mode_t)(LV_KEYBOARD_MODE_USER_1 + i);
                        lv_keyboard_set_map(tmp_kb, mode, s_empty_kb_map, s_empty_kb_ctrl);
                    }
                }
                repointed = true;
            }
            lv_obj_delete(tmp_scr);
        }
    }

    if (!repointed) {
        ESP_LOGE("lua_lvgl", "failed to repoint LVGL keyboard user maps; retaining buffers");
        return;
    }
    for (size_t i = 0; i < LUA_LVGL_KB_USER_MAP_COUNT; i++) {
        free_kb_map_slot(lv, i);
    }
#else
    (void)lv;
#endif
}

int lua_lvgl_keyboard_set_map(lua_State *L)
{
#if LV_USE_KEYBOARD
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *mode_name = luaL_checkstring(L, 2);
    lv_keyboard_mode_t mode = LV_KEYBOARD_MODE_TEXT_LOWER;
    if (lua_lvgl_parse_keyboard_mode(mode_name, &mode) != ESP_OK ||
            mode < LV_KEYBOARD_MODE_USER_1 || mode > LV_KEYBOARD_MODE_USER_4) {
        return luaL_error(L, "keyboard set_map mode must be user_1..user_4");
    }

    lua_lvgl_btnm_ext_t *map_ext = NULL;
    char err_buf[160] = {0};
    if (!build_btnm_map_safe(L, 3, &map_ext, err_buf, sizeof(err_buf))) {
        return luaL_error(L, "%s", err_buf);
    }

    size_t btn_count = 0;
    for (size_t i = 0; i + 1 < map_ext->count; i++) {
        if (strcmp(map_ext->items[i], "\n") != 0) {
            btn_count++;
        }
    }

    lv_buttonmatrix_ctrl_t *ctrl = calloc(btn_count > 0 ? btn_count : 1, sizeof(*ctrl));
    if (!ctrl) {
        btnm_ext_free(map_ext);
        return luaL_error(L, "lvgl keyboard ctrl map allocation failed");
    }
    if (!lua_isnoneornil(L, 4)) {
        if (!lua_istable(L, 4) || lua_rawlen(L, 4) != btn_count) {
            free(ctrl);
            btnm_ext_free(map_ext);
            return luaL_error(L, "keyboard ctrl_map must be an array matching button count (%d)", (int)btn_count);
        }
        for (size_t i = 1; i <= btn_count; i++) {
            lua_rawgeti(L, 4, (lua_Integer)i);
            bool ok = lua_isinteger(L, -1) != 0;
            lua_Integer v = ok ? lua_tointeger(L, -1) : 0;
            lua_pop(L, 1);
            if (!ok) {
                free(ctrl);
                btnm_ext_free(map_ext);
                return luaL_error(L, "keyboard ctrl_map entries must be integers");
            }
            ctrl[i - 1] = (lv_buttonmatrix_ctrl_t)v;
        }
    } else {
        for (size_t i = 0; i < btn_count; i++) {
            ctrl[i] = (lv_buttonmatrix_ctrl_t)(LV_BUTTONMATRIX_CTRL_POPOVER | 1);
        }
    }

    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        free(ctrl);
        btnm_ext_free(map_ext);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_obj_type_t type;
    const char *obj_err = NULL;
    lv_obj_t *obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_err);
    if (!obj || type != LUA_LVGL_OBJ_KEYBOARD) {
        lua_lvgl_unlock(L);
        free(ctrl);
        btnm_ext_free(map_ext);
        return luaL_error(L, "%s", obj ? "lvgl widget type mismatch" : obj_err);
    }

    size_t slot = (size_t)(mode - LV_KEYBOARD_MODE_USER_1);
    char **old_items = lv->kb_map_items[slot];
    size_t old_count = lv->kb_map_count[slot];
    lv_buttonmatrix_ctrl_t *old_ctrl = lv->kb_map_ctrl[slot];

    lv->kb_map_items[slot] = map_ext->items;
    lv->kb_map_count[slot] = map_ext->count;
    lv->kb_map_ctrl[slot] = ctrl;
    map_ext->items = NULL;
    map_ext->count = 0;
    free(map_ext);
    map_ext = NULL;

    lv_keyboard_set_map(obj, mode, (const char * const *)lv->kb_map_items[slot], lv->kb_map_ctrl[slot]);
    sync_keyboards_for_mode_locked(lv, obj, mode, (const char * const *)lv->kb_map_items[slot], lv->kb_map_ctrl[slot]);
    lua_lvgl_unlock(L);

    if (old_items) {
        for (size_t i = 0; i < old_count; i++) {
            free(old_items[i]);
            old_items[i] = NULL;
        }
        free(old_items);
        old_items = NULL;
    }
    free(old_ctrl);
    old_ctrl = NULL;
    lua_pushboolean(L, 1);
    return 1;
#else
    return luaL_error(L, "lvgl keyboard is not enabled in firmware");
#endif
}

int lua_lvgl_buttonmatrix_set_selected(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int index = (int)luaL_checkinteger(L, 2);

    luaL_argcheck(L, index > 0, 2, "index must be 1-based and positive");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_BUTTONMATRIX);
    lv_buttonmatrix_set_selected_button(obj, (uint32_t)(index - 1));
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_buttonmatrix_get_selected(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_BUTTONMATRIX);
    uint32_t selected = lv_buttonmatrix_get_selected_button(obj);

    lua_lvgl_unlock(L);
    if (selected == LV_BUTTONMATRIX_BUTTON_NONE) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, (lua_Integer)selected + 1);
    }
    return 1;
}

int lua_lvgl_buttonmatrix_get_button_text(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int index = (int)luaL_checkinteger(L, 2);
    char buf[128] = {0};
    char *heap = NULL;
    bool copy_ok = true;

    luaL_argcheck(L, index > 0, 2, "index must be 1-based and positive");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_BUTTONMATRIX);
    const char *text = lv_buttonmatrix_get_button_text(obj, (uint32_t)(index - 1));
    copy_ok = lua_lvgl_copy_text_locked(text, buf, sizeof(buf), &heap);
    lua_lvgl_unlock(L);
    return lua_lvgl_push_copied_text(L, copy_ok, buf, heap);
}

int lua_lvgl_buttonmatrix_set_one_checked(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    bool one_checked = lua_toboolean(L, 2) != 0;
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_BUTTONMATRIX);

    lv_buttonmatrix_set_one_checked(obj, one_checked);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

typedef struct {
    char *left[LV_IMAGEBUTTON_STATE_NUM];
    char *mid[LV_IMAGEBUTTON_STATE_NUM];
    char *right[LV_IMAGEBUTTON_STATE_NUM];
} lua_lvgl_imgbtn_ext_t;

static void imgbtn_ext_free(void *ext)
{
    lua_lvgl_imgbtn_ext_t *ib = (lua_lvgl_imgbtn_ext_t *)ext;

    if (!ib) {
        return;
    }
    for (int i = 0; i < LV_IMAGEBUTTON_STATE_NUM; i++) {
        free(ib->left[i]);
        free(ib->mid[i]);
        free(ib->right[i]);
    }
    free(ib);
}

/* --- Imagebutton --- */
static int lua_lvgl_imagebutton(lua_State *L)
{
#if LV_USE_IMAGEBUTTON
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"src", NULL};
    const char *src = NULL;
    lua_lvgl_imgbtn_ext_t *ext = NULL;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "imagebutton", fields);
    if (has_opts) {
        src = lua_lvgl_get_opt_string_field(L, 2, "src");
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (src) {
        ext = calloc(1, sizeof(*ext));
        size_t len = strlen(src);
        char *copy = ext ? malloc(len + 1) : NULL;
        if (!ext || !copy) {
            free(copy);
            free(ext);
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl imagebutton src allocation failed");
        }
        memcpy(copy, src, len + 1);
        ext->mid[LV_IMAGEBUTTON_STATE_RELEASED] = copy;
    }
    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_imagebutton_create, "imagebutton",
                                                &common, ext, ext ? imgbtn_ext_free : NULL);
    if (ext) {
        lv_imagebutton_set_src(obj, LV_IMAGEBUTTON_STATE_RELEASED, NULL,
                               ext->mid[LV_IMAGEBUTTON_STATE_RELEASED], NULL);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_IMAGEBUTTON, &common,
                                                ext, ext ? imgbtn_ext_free : NULL);
#else
    return luaL_error(L, "lvgl imagebutton is not enabled in firmware");
#endif
}

int lua_lvgl_imagebutton_set_src(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_imagebutton_state_t state;
    luaL_checktype(L, 2, LUA_TSTRING);
    if (parse_imagebutton_state(lua_tostring(L, 2), &state) != ESP_OK) {
        return luaL_error(L, "lvgl imagebutton state is invalid");
    }
    luaL_checktype(L, 3, LUA_TSTRING);
    const char *mid_arg = lua_tostring(L, 3);
    const char *left_arg = NULL;
    const char *right_arg = NULL;
    if (!lua_isnoneornil(L, 4)) {
        luaL_checktype(L, 4, LUA_TSTRING);
        left_arg = lua_tostring(L, 4);
    }
    if (!lua_isnoneornil(L, 5)) {
        luaL_checktype(L, 5, LUA_TSTRING);
        right_arg = lua_tostring(L, 5);
    }

    char *new_mid = strdup(mid_arg);
    char *new_left = left_arg ? strdup(left_arg) : NULL;
    char *new_right = right_arg ? strdup(right_arg) : NULL;
    lua_lvgl_imgbtn_ext_t *spare_ext = calloc(1, sizeof(*spare_ext));
    if (!new_mid || (left_arg && !new_left) || (right_arg && !new_right) || !spare_ext) {
        free(new_mid);
        free(new_left);
        free(new_right);
        free(spare_ext);
        return luaL_error(L, "lvgl imagebutton src allocation failed");
    }

    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        free(new_mid);
        free(new_left);
        free(new_right);
        free(spare_ext);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_obj_type_t type = LUA_LVGL_OBJ_GENERIC;
    const char *obj_err = NULL;
    lv_obj_t *obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_err);
    if (!obj || type != LUA_LVGL_OBJ_IMAGEBUTTON) {
        lua_lvgl_unlock(L);
        free(new_mid);
        free(new_left);
        free(new_right);
        free(spare_ext);
        return luaL_error(L, "%s", obj ? "lvgl widget type mismatch" : obj_err);
    }

    lua_lvgl_imgbtn_ext_t *ext = (lua_lvgl_imgbtn_ext_t *)ud->record->ext;
    if (!ext) {
        ext = spare_ext;
        lua_lvgl_record_set_ext(ud->record, ext, imgbtn_ext_free);
    } else {
        free(spare_ext);
    }
    lv_imagebutton_set_src(obj, state, new_left, new_mid, new_right);
    free(ext->left[state]);
    free(ext->mid[state]);
    free(ext->right[state]);
    ext->left[state] = new_left;
    ext->mid[state] = new_mid;
    ext->right[state] = new_right;
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_imagebutton_set_button_state(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_imagebutton_state_t state;

    if (parse_imagebutton_state(luaL_checkstring(L, 2), &state) != ESP_OK) {
        return luaL_error(L, "lvgl imagebutton state is invalid");
    }
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_IMAGEBUTTON);
    lv_imagebutton_set_state(obj, state);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

/* --- LED --- */
static int lua_lvgl_led(lua_State *L)
{
#if LV_USE_LED
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"color", "brightness", "lit", NULL};
    bool has_color = false, has_bri = false, has_lit = false, lit = false;
    lv_color_t color = {0};
    int brightness = 255;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "led", fields);
    if (has_opts) {
        lua_getfield(L, 2, "color");
        if (!lua_isnil(L, -1)) {
            has_color = true;
            if (lua_lvgl_parse_color(L, -1, &color) != ESP_OK) {
                lua_pop(L, 1);
                return luaL_error(L, "lvgl led color is invalid");
            }
        }
        lua_pop(L, 1);
        if (lua_lvgl_has_field(L, 2, "brightness")) {
            has_bri = true;
            brightness = lua_lvgl_get_opt_int_field(L, 2, "brightness", 255);
            if (brightness < 0 || brightness > 255) {
                return luaL_error(L, "lvgl led brightness must be in [0, 255]");
            }
        }
        if (lua_lvgl_has_field(L, 2, "lit")) {
            has_lit = true;
            lit = lua_lvgl_get_opt_bool_field(L, 2, "lit", false);
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_led_create, "led", &common, NULL, NULL);
    if (has_color) {
        lv_led_set_color(obj, color);
    }
    if (has_lit) {
        if (lit) {
            lv_led_on(obj);
        } else {
            lv_led_off(obj);
        }
    }
    if (has_bri) {
        lv_led_set_brightness(obj, (uint8_t)brightness);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_LED, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl led is not enabled in firmware");
#endif
}

int lua_lvgl_led_set_color(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_color_t color;

    if (lua_lvgl_parse_color(L, 2, &color) != ESP_OK) {
        return luaL_error(L, "lvgl color must be a 0xRRGGBB number or '#RRGGBB' string");
    }
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_LED);
    lv_led_set_color(obj, color);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_led_set_brightness(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer bri = luaL_checkinteger(L, 2);

    luaL_argcheck(L, bri >= 0 && bri <= 255, 2, "brightness must be in [0, 255]");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_LED);
    lv_led_set_brightness(obj, (uint8_t)bri);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_led_get_brightness(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_LED);
    uint8_t value = lv_led_get_brightness(obj);

    lua_lvgl_unlock(L);
    lua_pushinteger(L, value);
    return 1;
}

int lua_lvgl_led_turn_on(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_LED, lv_led_on);
}

int lua_lvgl_led_turn_off(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_LED, lv_led_off);
}

int lua_lvgl_led_toggle(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_LED, lv_led_toggle);
}

/* --- Menu --- */
static int lua_lvgl_menu(lua_State *L)
{
#if LV_USE_MENU
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {NULL};

    lua_lvgl_parse_common_opts(L, 2, "menu", fields, &common);
    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_menu_create, "menu", &common, NULL, NULL);
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_MENU, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl menu is not enabled in firmware");
#endif
}

int lua_lvgl_menu_page(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *title = lua_isnoneornil(L, 2) ? NULL : luaL_checkstring(L, 2);
    lv_obj_t *menu = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_MENU);
    lv_obj_t *page = lv_menu_page_create(menu, title);

    if (!page || !lua_lvgl_push_obj(L, page, LUA_LVGL_OBJ_MENU_PAGE)) {
        if (page) {
            lv_obj_delete(page);
        }
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

static int push_menu_child(lua_State *L, lua_lvgl_obj_type_t type, lv_obj_t *(*fn)(lv_obj_t *), const char *what)
{
    lua_lvgl_obj_ud_t *menu_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 2);
    lv_obj_t *menu = lua_lvgl_lock_object(L, menu_ud, LUA_LVGL_OBJ_MENU);
    const char *parent_err = NULL;
    lv_obj_t *parent = lua_lvgl_validate_ud_locked(parent_ud, NULL, &parent_err);

    (void)menu;
    if (!parent) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", parent_err);
    }
    lv_obj_t *child = fn(parent);

    if (!child || !lua_lvgl_push_obj(L, child, type)) {
        if (child) {
            lv_obj_delete(child);
        }
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl %s create failed", what);
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_menu_cont(lua_State *L)
{
    return push_menu_child(L, LUA_LVGL_OBJ_MENU_CONT, lv_menu_cont_create, "menu cont");
}

int lua_lvgl_menu_section(lua_State *L)
{
    return push_menu_child(L, LUA_LVGL_OBJ_MENU_SECTION, lv_menu_section_create, "menu section");
}

int lua_lvgl_menu_separator(lua_State *L)
{
    return push_menu_child(L, LUA_LVGL_OBJ_MENU_SEPARATOR, lv_menu_separator_create, "menu separator");
}

static int menu_set_page_common(lua_State *L, bool sidebar)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_obj_ud_t *page_ud = lua_isnoneornil(L, 2) ? NULL : lua_lvgl_check_ud(L, 2);
    lv_obj_t *menu = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_MENU);
    lv_obj_t *page = NULL;

    if (page_ud) {
        lua_lvgl_obj_type_t pt;
        const char *pe = NULL;
        page = lua_lvgl_validate_ud_locked(page_ud, &pt, &pe);
        if (!page || pt != LUA_LVGL_OBJ_MENU_PAGE) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "%s", page ? "lvgl menu_page required" : pe);
        }
    }
    if (sidebar) {
        lv_menu_set_sidebar_page(menu, page);
    } else {
        lv_menu_set_page(menu, page);
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_menu_set_page(lua_State *L)
{
    return menu_set_page_common(L, false);
}
int lua_lvgl_menu_set_sidebar_page(lua_State *L)
{
    return menu_set_page_common(L, true);
}

int lua_lvgl_menu_set_mode_header(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_menu_mode_header_t mode;

    if (parse_menu_header(luaL_checkstring(L, 2), &mode) != ESP_OK) {
        return luaL_error(L, "lvgl menu header mode is invalid");
    }
    lv_obj_t *menu = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_MENU);
    lv_menu_set_mode_header(menu, mode);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_menu_set_root_back_button(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    bool en = lua_toboolean(L, 2) != 0;
    lv_obj_t *menu = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_MENU);

    lv_menu_set_mode_root_back_button(menu, en ? LV_MENU_ROOT_BACK_BUTTON_ENABLED : LV_MENU_ROOT_BACK_BUTTON_DISABLED);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_menu_clear_history(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_MENU, lv_menu_clear_history);
}

/* --- Msgbox --- */
static int lua_lvgl_msgbox(lua_State *L)
{
#if LV_USE_MSGBOX
    lua_lvgl_obj_ud_t *parent_ud = lua_isnoneornil(L, 1) ? NULL : lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"title", "text", "buttons", "close_button", NULL};
    const char *title = NULL, *text = NULL;
    bool close_btn = false;

    const char **btn_labels = NULL;
    size_t btn_count = 0;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "msgbox", fields);
    if (has_opts) {
        title = lua_lvgl_get_opt_string_field(L, 2, "title");
        text = lua_lvgl_get_opt_string_field(L, 2, "text");
        close_btn = lua_lvgl_get_opt_bool_field(L, 2, "close_button", false);
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (common.has_opts) {
        lua_getfield(L, 2, "buttons");
        if (!lua_isnil(L, -1)) {
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                lua_lvgl_free_common_opts(L, &common);
                return luaL_error(L, "lvgl msgbox buttons must be a table");
            }
            btn_count = lua_rawlen(L, -1);
            if (btn_count > 0) {
                btn_labels = calloc(btn_count, sizeof(*btn_labels));
                if (!btn_labels) {
                    lua_pop(L, 1);
                    lua_lvgl_free_common_opts(L, &common);
                    return luaL_error(L, "lvgl msgbox buttons allocation failed");
                }
                for (size_t i = 1; i <= btn_count; i++) {
                    lua_rawgeti(L, -1, (lua_Integer)i);
                    if (lua_type(L, -1) != LUA_TSTRING) {
                        lua_pop(L, 2);
                        free(btn_labels);
                        lua_lvgl_free_common_opts(L, &common);
                        return luaL_error(L, "lvgl msgbox button label must be a string");
                    }
                    btn_labels[i - 1] = lua_tostring(L, -1);
                    lua_pop(L, 1);
                }
            }
        }
        lua_pop(L, 1);
    }

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_msgbox_create, "msgbox", &common, btn_labels, NULL);
    if (title) {
        lv_msgbox_add_title(obj, title);
    }
    if (text) {
        lv_msgbox_add_text(obj, text);
    }
    for (size_t i = 0; i < btn_count; i++) {
        lv_msgbox_add_footer_button(obj, btn_labels[i]);
    }
    free(btn_labels);
    if (close_btn) {
        lv_msgbox_add_close_button(obj);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_MSGBOX, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl msgbox is not enabled in firmware");
#endif
}

static int msgbox_push_child(lua_State *L, lv_obj_t *child)
{
    if (!child || !lua_lvgl_push_obj(L, child, LUA_LVGL_OBJ_MSGBOX_CHILD)) {
        if (child) {
            lv_obj_delete(child);
        }
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl msgbox child allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_msgbox_add_title(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_MSGBOX);
    return msgbox_push_child(L, lv_msgbox_add_title(obj, text));
}

int lua_lvgl_msgbox_add_text(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_MSGBOX);
    return msgbox_push_child(L, lv_msgbox_add_text(obj, text));
}

int lua_lvgl_msgbox_add_footer_button(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_MSGBOX);
    return msgbox_push_child(L, lv_msgbox_add_footer_button(obj, text));
}

int lua_lvgl_msgbox_add_close_button(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_MSGBOX);
    return msgbox_push_child(L, lv_msgbox_add_close_button(obj));
}

int lua_lvgl_msgbox_close(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_MSGBOX, lv_msgbox_close);
}

int lua_lvgl_msgbox_close_async(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_MSGBOX, lv_msgbox_close_async);
}

/* --- Spinbox --- */
static int lua_lvgl_spinbox(lua_State *L)
{
#if LV_USE_SPINBOX
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"min", "max", "value", "step", "digit_count", "dec_point_pos", "rollover", NULL};
    int min_v = 0, max_v = 100, val = 0, step = 1, digits = 4, dec = 0;
    bool has_step = false, has_fmt = false, has_roll = false, rollover = false;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "spinbox", fields);
    if (has_opts) {
        min_v = lua_lvgl_get_opt_int_field(L, 2, "min", 0);
        max_v = lua_lvgl_get_opt_int_field(L, 2, "max", 100);
        if (max_v <= min_v) {
            return luaL_error(L, "lvgl option 'max' must be greater than 'min'");
        }
        val = lua_lvgl_get_opt_int_field(L, 2, "value", 0);
        if (lua_lvgl_has_field(L, 2, "step")) {
            has_step = true;
            step = lua_lvgl_get_opt_int_field(L, 2, "step", 1);
            if (step <= 0) {
                return luaL_error(L, "lvgl option 'step' must be positive");
            }
        }
        if (lua_lvgl_has_field(L, 2, "digit_count") || lua_lvgl_has_field(L, 2, "dec_point_pos")) {
            has_fmt = true;
            digits = lua_lvgl_get_opt_int_field(L, 2, "digit_count", 4);
            dec = lua_lvgl_get_opt_int_field(L, 2, "dec_point_pos", 0);
            if (digits < 1 || digits > 10 || dec < 0 || dec > digits) {
                return luaL_error(L, "lvgl spinbox digit_count or dec_point_pos is out of range");
            }
        }
        if (lua_lvgl_has_field(L, 2, "rollover")) {
            has_roll = true;
            rollover = lua_lvgl_get_opt_bool_field(L, 2, "rollover", false);
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_spinbox_create, "spinbox", &common, NULL, NULL);
    lv_spinbox_set_range(obj, min_v, max_v);
    lv_spinbox_set_value(obj, val);
    if (has_step) {
        lv_spinbox_set_step(obj, (uint32_t)step);
    }
    if (has_fmt) {
        lv_spinbox_set_digit_format(obj, (uint32_t)digits, (uint32_t)dec);
    }
    if (has_roll) {
        lv_spinbox_set_rollover(obj, rollover);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_SPINBOX, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl spinbox is not enabled in firmware");
#endif
}

int lua_lvgl_spinbox_set_step(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer step = luaL_checkinteger(L, 2);

    luaL_argcheck(L, step > 0, 2, "step must be positive");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_SPINBOX);
    lv_spinbox_set_step(obj, (uint32_t)step);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_spinbox_get_step(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_SPINBOX);
    int32_t step = lv_spinbox_get_step(obj);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, step);
    return 1;
}

int lua_lvgl_spinbox_increment(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_SPINBOX, lv_spinbox_increment);
}

int lua_lvgl_spinbox_decrement(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_SPINBOX, lv_spinbox_decrement);
}

int lua_lvgl_spinbox_step_next(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_SPINBOX, lv_spinbox_step_next);
}

int lua_lvgl_spinbox_step_prev(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_SPINBOX, lv_spinbox_step_prev);
}

/* --- Tabview --- */
static int lua_lvgl_tabview(lua_State *L)
{
#if LV_USE_TABVIEW
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"tab_bar_position", "tab_bar_size", NULL};
    bool has_pos = false, has_sz = false;
    lv_dir_t dir = LV_DIR_TOP;
    int bar_sz = 40;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "tabview", fields);
    if (has_opts) {
        if (lua_lvgl_has_field(L, 2, "tab_bar_position")) {
            has_pos = true;
            if (lua_lvgl_parse_dir(lua_lvgl_get_opt_string_field(L, 2, "tab_bar_position"), &dir) != ESP_OK) {
                return luaL_error(L, "lvgl tabview tab_bar_position is invalid");
            }
        }
        if (lua_lvgl_has_field(L, 2, "tab_bar_size")) {
            has_sz = true;
            bar_sz = lua_lvgl_get_opt_int_field(L, 2, "tab_bar_size", 40);
            if (bar_sz <= 0) {
                return luaL_error(L, "lvgl option 'tab_bar_size' must be positive");
            }
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_tabview_create, "tabview", &common, NULL, NULL);
    if (has_pos) {
        lv_tabview_set_tab_bar_position(obj, dir);
    }
    if (has_sz) {
        lv_tabview_set_tab_bar_size(obj, bar_sz);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_TABVIEW, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl tabview is not enabled in firmware");
#endif
}

int lua_lvgl_tabview_add_tab(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *name = luaL_checkstring(L, 2);
    lv_obj_t *tv = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TABVIEW);
    lv_obj_t *tab = lv_tabview_add_tab(tv, name);

    if (!tab || !lua_lvgl_push_obj(L, tab, LUA_LVGL_OBJ_TAB_PAGE)) {
        if (tab) {
            lv_obj_delete(tab);
        }
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_tabview_set_active(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int index = (int)luaL_checkinteger(L, 2);
    bool anim = lua_toboolean(L, 3) != 0;

    luaL_argcheck(L, index > 0, 2, "index must be 1-based and positive");
    lv_obj_t *tv = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TABVIEW);
    lv_tabview_set_active(tv, (uint32_t)(index - 1), anim ? LV_ANIM_ON : LV_ANIM_OFF);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_tabview_get_active(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *tv = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TABVIEW);
    uint32_t active = lv_tabview_get_tab_active(tv);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, active + 1);
    return 1;
}

int lua_lvgl_tabview_get_tab_count(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *tv = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TABVIEW);
    uint32_t count = lv_tabview_get_tab_count(tv);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, count);
    return 1;
}

int lua_lvgl_tabview_set_tab_text(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int index = (int)luaL_checkinteger(L, 2);
    const char *text = luaL_checkstring(L, 3);

    luaL_argcheck(L, index > 0, 2, "index must be 1-based and positive");
    lv_obj_t *tv = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TABVIEW);
    lv_tabview_set_tab_text(tv, (uint32_t)(index - 1), text);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

/* --- Tileview --- */
static int lua_lvgl_tileview(lua_State *L)
{
#if LV_USE_TILEVIEW
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {NULL};

    lua_lvgl_parse_common_opts(L, 2, "tileview", fields, &common);
    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_tileview_create, "tileview", &common, NULL, NULL);
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_TILEVIEW, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl tileview is not enabled in firmware");
#endif
}

int lua_lvgl_tileview_add_tile(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int col = (int)luaL_checkinteger(L, 2);
    int row = (int)luaL_checkinteger(L, 3);
    lv_dir_t dir;

    luaL_argcheck(L, col > 0 && row > 0, 2, "col and row are 1-based and must be positive");
    if (lua_lvgl_parse_dir(lua_isnoneornil(L, 4) ? "all" : luaL_checkstring(L, 4), &dir) != ESP_OK) {
        return luaL_error(L, "lvgl tileview dir is invalid");
    }
    lv_obj_t *tv = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TILEVIEW);
    lv_obj_t *tile = lv_tileview_add_tile(tv, (uint8_t)(col - 1), (uint8_t)(row - 1), dir);
    if (!tile || !lua_lvgl_push_obj(L, tile, LUA_LVGL_OBJ_TILE)) {
        if (tile) {
            lv_obj_delete(tile);
        }
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_tileview_set_tile(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_obj_ud_t *tile_ud = lua_lvgl_check_ud(L, 2);
    bool anim = lua_toboolean(L, 3) != 0;
    esp_err_t err = lua_lvgl_lock(L);
    const char *obj_err = NULL;
    lua_lvgl_obj_type_t t1, t2;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lv_obj_t *tv = lua_lvgl_validate_ud_locked(ud, &t1, &obj_err);
    lv_obj_t *tile = tv ? lua_lvgl_validate_ud_locked(tile_ud, &t2, &obj_err) : NULL;
    if (!tv || t1 != LUA_LVGL_OBJ_TILEVIEW || !tile || t2 != LUA_LVGL_OBJ_TILE) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", obj_err ? obj_err : "lvgl widget type mismatch");
    }
    lv_tileview_set_tile(tv, tile, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_tileview_set_tile_by_index(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int col = (int)luaL_checkinteger(L, 2);
    int row = (int)luaL_checkinteger(L, 3);
    bool anim = lua_toboolean(L, 4) != 0;

    luaL_argcheck(L, col > 0 && row > 0, 2, "col and row are 1-based and must be positive");
    lv_obj_t *tv = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TILEVIEW);
    lv_tileview_set_tile_by_index(tv, (uint32_t)(col - 1), (uint32_t)(row - 1), anim ? LV_ANIM_ON : LV_ANIM_OFF);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_tileview_get_active_tile(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *tv = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TILEVIEW);
    lv_obj_t *tile = lv_tileview_get_tile_active(tv);

    if (!tile || !lua_lvgl_push_obj(L, tile, LUA_LVGL_OBJ_TILE)) {
        lua_lvgl_unlock(L);
        lua_pushnil(L);
        return 1;
    }
    lua_lvgl_unlock(L);
    return 1;
}

/* --- Window --- */
static int lua_lvgl_window(lua_State *L)
{
#if LV_USE_WIN
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {NULL};

    lua_lvgl_parse_common_opts(L, 2, "window", fields, &common);
    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_win_create, "window", &common, NULL, NULL);
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_WINDOW, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl window is not enabled in firmware");
#endif
}

int lua_lvgl_window_add_title(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    lv_obj_t *win = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_WINDOW);
    lv_obj_t *child = lv_win_add_title(win, text);

    if (!child || !lua_lvgl_push_obj(L, child, LUA_LVGL_OBJ_LABEL)) {
        if (child) {
            lv_obj_delete(child);
        }
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_window_add_button(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *icon = lua_isnoneornil(L, 2) ? NULL : luaL_checkstring(L, 2);
    int width = lua_isnoneornil(L, 3) ? 32 : (int)luaL_checkinteger(L, 3);
    lv_obj_t *win = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_WINDOW);
    lv_obj_t *child = lv_win_add_button(win, icon, width);

    if (!child || !lua_lvgl_push_obj(L, child, LUA_LVGL_OBJ_BUTTON)) {
        if (child) {
            lv_obj_delete(child);
        }
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_window_get_header(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *win = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_WINDOW);
    lv_obj_t *child = lv_win_get_header(win);

    if (!lua_lvgl_push_obj(L, child, LUA_LVGL_OBJ_WINDOW_CHILD)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_window_get_content(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *win = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_WINDOW);
    lv_obj_t *child = lv_win_get_content(win);

    if (!lua_lvgl_push_obj(L, child, LUA_LVGL_OBJ_WINDOW_CHILD)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

const luaL_Reg lua_lvgl_nav_widget_funcs[] = {
    {"buttonmatrix", lua_lvgl_buttonmatrix},
    {"imagebutton", lua_lvgl_imagebutton},
    {"led", lua_lvgl_led},
    {"menu", lua_lvgl_menu},
    {"msgbox", lua_lvgl_msgbox},
    {"spinbox", lua_lvgl_spinbox},
    {"tabview", lua_lvgl_tabview},
    {"tileview", lua_lvgl_tileview},
    {"window", lua_lvgl_window},
    {NULL, NULL},
};
