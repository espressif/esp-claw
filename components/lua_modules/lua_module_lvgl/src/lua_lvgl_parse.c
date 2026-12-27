/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"
#include <ctype.h>

int lua_lvgl_get_opt_int_field(lua_State *L, int index, const char *field, int default_value)
{
    int value = default_value;

    lua_getfield(L, index, field);
    if (!lua_isnil(L, -1)) {
        if (!lua_isinteger(L, -1)) {
            luaL_error(L, "lvgl option '%s' must be an integer", field);
        }
        value = (int)lua_tointeger(L, -1);
    }
    lua_pop(L, 1);
    return value;
}

const char *lua_lvgl_get_opt_string_field(lua_State *L, int index, const char *field)
{
    const char *value = NULL;

    lua_getfield(L, index, field);
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TSTRING) {
            lua_pop(L, 1);
            luaL_error(L, "lvgl option '%s' must be a string", field);
        }
        value = lua_tostring(L, -1);
    }
    lua_pop(L, 1);
    return value;
}

bool lua_lvgl_get_opt_bool_field(lua_State *L, int index, const char *field, bool default_value)
{
    bool value = default_value;

    lua_getfield(L, index, field);
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TBOOLEAN);
        value = lua_toboolean(L, -1);
    }
    lua_pop(L, 1);
    return value;
}

bool lua_lvgl_has_field(lua_State *L, int index, const char *field)
{
    bool has_field;

    lua_getfield(L, index, field);
    has_field = !lua_isnil(L, -1);
    lua_pop(L, 1);
    return has_field;
}

bool lua_lvgl_opt_table(lua_State *L, int index)
{
    if (lua_isnoneornil(L, index)) {
        return false;
    }
    luaL_checktype(L, index, LUA_TTABLE);
    return true;
}

static bool field_listed(const char *key, const char *const *const *lists)
{
    for (; *lists; lists++) {
        for (const char *const *field = *lists; *field; field++) {
            if (strcmp(key, *field) == 0) {
                return true;
            }
        }
    }
    return false;
}

static bool check_opt_fields_safe(lua_State *L, int index, const char *what, const char *const *const *lists,
                                  char *err, size_t err_sz)
{
    if (lua_isnoneornil(L, index)) {
        return true;
    }
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl %s options must be a table", what);
        return false;
    }
    index = lua_absindex(L, index);
    lua_pushnil(L);
    while (lua_next(L, index)) {
        lua_pop(L, 1);
        if (lua_type(L, -1) != LUA_TSTRING || !field_listed(lua_tostring(L, -1), lists)) {
            const char *k = luaL_tolstring(L, -1, NULL);
            if (k && field_listed("style", lists) && lua_lvgl_is_style_field_name(k)) {
                snprintf(err, err_sz, "lvgl %s has unknown option '%s'; put style properties inside opts.style", what, k);
            } else {
                snprintf(err, err_sz, "lvgl %s has unknown option '%s'", what, k ? k : "<unknown>");
            }
            lua_pop(L, 2);
            return false;
        }
    }
    return true;
}

void lua_lvgl_check_opt_fields(lua_State *L, int index, const char *what, const char *const *const *lists)
{
    if (!lua_lvgl_opt_table(L, index)) {
        return;
    }
    char err[160] = {0};
    if (!check_opt_fields_safe(L, index, what, lists, err, sizeof(err))) {
        luaL_error(L, "%s", err);
    }
}

esp_err_t lua_lvgl_parse_color_alpha(lua_State *L, int index, lv_color_t *out_color, bool *out_has_alpha, lv_opa_t *out_alpha)
{
    uint32_t value = 0;

    if (out_has_alpha) {
        *out_has_alpha = false;
    }
    if (lua_isinteger(L, index)) {
        lua_Integer raw = lua_tointeger(L, index);
        if (raw < 0 || raw > 0xFFFFFF) {
            return ESP_ERR_INVALID_ARG;
        }
        value = (uint32_t)raw;
    } else if (lua_type(L, index) == LUA_TSTRING) {
        const char *text = lua_tostring(L, index);
        size_t len = text ? strlen(text) : 0;
        char *end = NULL;

        if (!text || text[0] != '#' || (len != 7 && !(out_has_alpha && len == 9))) {
            return ESP_ERR_INVALID_ARG;
        }
        for (size_t i = 1; i < len; i++) {
            if (!isxdigit((unsigned char)text[i])) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        uint32_t parsed = (uint32_t)strtoul(text + 1, &end, 16);
        if (!end || *end != '\0') {
            return ESP_ERR_INVALID_ARG;
        }
        if (len == 9) {
            value = (parsed >> 8) & 0xFFFFFFU;
            if (out_has_alpha) {
                *out_has_alpha = true;
            }
            if (out_alpha) {
                *out_alpha = (lv_opa_t)(parsed & 0xFFU);
            }
        } else {
            value = parsed;
        }
    } else {
        return ESP_ERR_INVALID_ARG;
    }

    *out_color = lv_color_hex(value);
    (void)L;
    return ESP_OK;
}

esp_err_t lua_lvgl_parse_color(lua_State *L, int index, lv_color_t *out_color)
{
    return lua_lvgl_parse_color_alpha(L, index, out_color, NULL, NULL);
}

int32_t lua_lvgl_parse_coord(lua_State *L, int index, const char *field, bool allow_zero)
{
    index = lua_absindex(L, index);
    if (lua_isinteger(L, index)) {
        lua_Integer v = lua_tointeger(L, index);
        if (!allow_zero && v <= 0) {
            luaL_error(L, "lvgl option '%s' must be positive", field);
        }
        if (allow_zero && v < 0) {
            luaL_error(L, "lvgl option '%s' must be non-negative", field);
        }
        if (v > LV_COORD_MAX) {
            luaL_error(L, "lvgl option '%s' is out of range", field);
        }
        return (int32_t)v;
    }
    if (lua_type(L, index) == LUA_TSTRING) {
        const char *str = lua_tostring(L, index);
        if (strcmp(str, "content") == 0) {
            return LV_SIZE_CONTENT;
        }
        char *end = NULL;
        long pct = strtol(str, &end, 10);
        if (end && end != str && strcmp(end, "%") == 0 && pct >= 0 && pct <= 1000) {
            return LV_PCT((int32_t)pct);
        }
        luaL_error(L, "lvgl option '%s' must be a number, 'content', or '<N>%%'", field);
    }
    luaL_error(L, "lvgl option '%s' must be a number, 'content', or '<N>%%'", field);
    return 0;
}

esp_err_t lua_lvgl_lookup_enum(const lua_lvgl_enum_entry_t *entries, size_t count, const char *value,
                               int32_t *out, bool has_default, int32_t default_val)
{
    if (!value) {
        if (has_default) {
            *out = default_val;
            return ESP_OK;
        }
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < count; i++) {
        if (strcmp(value, entries[i].name) == 0) {
            *out = entries[i].value;
            return ESP_OK;
        }
    }
    return ESP_ERR_INVALID_ARG;
}

esp_err_t lua_lvgl_parse_align(const char *value, lv_align_t *out_align)
{
    static const lua_lvgl_enum_entry_t s_aligns[] = {
        {"top_left", LV_ALIGN_TOP_LEFT},
        {"default", LV_ALIGN_TOP_LEFT},
        {"top_mid", LV_ALIGN_TOP_MID},
        {"top", LV_ALIGN_TOP_MID},
        {"top_right", LV_ALIGN_TOP_RIGHT},
        {"bottom_left", LV_ALIGN_BOTTOM_LEFT},
        {"bottom_mid", LV_ALIGN_BOTTOM_MID},
        {"bottom", LV_ALIGN_BOTTOM_MID},
        {"bottom_right", LV_ALIGN_BOTTOM_RIGHT},
        {"left_mid", LV_ALIGN_LEFT_MID},
        {"left", LV_ALIGN_LEFT_MID},
        {"right_mid", LV_ALIGN_RIGHT_MID},
        {"right", LV_ALIGN_RIGHT_MID},
        {"center", LV_ALIGN_CENTER},
        {"centre", LV_ALIGN_CENTER},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_aligns, value, out_align, true, LV_ALIGN_TOP_LEFT);
    return err;
}

static bool parse_part_token(const char *tok, size_t len, bool allow_any, lv_part_t *out_part)
{
    static const struct {
        const char *name;
        lv_part_t part;
    } s_parts[] = {
        {"main", LV_PART_MAIN},
        {"scrollbar", LV_PART_SCROLLBAR},
        {"indicator", LV_PART_INDICATOR},
        {"knob", LV_PART_KNOB},
        {"selected", LV_PART_SELECTED},
        {"items", LV_PART_ITEMS},
        {"cursor", LV_PART_CURSOR},
        {"custom_first", LV_PART_CUSTOM_FIRST},
    };
    if (allow_any && len == 3 && strncmp(tok, "any", 3) == 0) {
        *out_part = LV_PART_ANY;
        return true;
    }
    for (size_t i = 0; i < sizeof(s_parts) / sizeof(s_parts[0]); i++) {
        if (strlen(s_parts[i].name) == len && strncmp(tok, s_parts[i].name, len) == 0) {
            *out_part = s_parts[i].part;
            return true;
        }
    }
    return false;
}

static const lua_lvgl_enum_entry_t s_state_entries[] = {
    {"checked", LV_STATE_CHECKED},
    {"disabled", LV_STATE_DISABLED},
    {"focused", LV_STATE_FOCUSED},
    {"focus_key", LV_STATE_FOCUS_KEY},
    {"edited", LV_STATE_EDITED},
    {"hovered", LV_STATE_HOVERED},
    {"pressed", LV_STATE_PRESSED},
    {"scrolled", LV_STATE_SCROLLED},
};

static bool parse_state_token(const char *tok, size_t len, bool allow_any, lv_state_t *out_state)
{
    if (allow_any && len == 3 && strncmp(tok, "any", 3) == 0) {
        *out_state = LV_STATE_ANY;
        return true;
    }
    if (len == 7 && strncmp(tok, "default", 7) == 0) {
        *out_state = LV_STATE_DEFAULT;
        return true;
    }
    for (size_t i = 0; i < sizeof(s_state_entries) / sizeof(s_state_entries[0]); i++) {
        if (strlen(s_state_entries[i].name) == len && strncmp(tok, s_state_entries[i].name, len) == 0) {
            *out_state = (lv_state_t)s_state_entries[i].value;
            return true;
        }
    }
    return false;
}

esp_err_t lua_lvgl_parse_selector(const char *str, bool allow_any, lv_style_selector_t *out_selector)
{
    if (!str) {
        *out_selector = LV_PART_MAIN | LV_STATE_DEFAULT;
        return ESP_OK;
    }
    if (str[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (allow_any && strcmp(str, "any") == 0) {
        *out_selector = (lv_style_selector_t)LV_PART_ANY | (lv_style_selector_t)LV_STATE_ANY;
        return ESP_OK;
    }

    lv_part_t part = LV_PART_MAIN;
    lv_state_t state = LV_STATE_DEFAULT;
    const char *p = str;
    bool first = true;

    while (*p) {
        const char *colon = strchr(p, ':');
        size_t len = colon ? (size_t)(colon - p) : strlen(p);
        if (len == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        if (first) {
            first = false;
            if (parse_part_token(p, len, allow_any, &part)) {
                /* Token consumed as part. */
            } else {
                lv_state_t st = LV_STATE_DEFAULT;
                if (!parse_state_token(p, len, allow_any, &st)) {
                    return ESP_ERR_INVALID_ARG;
                }
                state |= st;
            }
        } else {
            lv_state_t st = LV_STATE_DEFAULT;
            if (!parse_state_token(p, len, allow_any, &st)) {
                return ESP_ERR_INVALID_ARG;
            }
            state |= st;
        }
        if (!colon) {
            break;
        }
        p = colon + 1;
        if (*p == '\0') {
            return ESP_ERR_INVALID_ARG;
        }
    }

    *out_selector = (lv_style_selector_t)part | (lv_style_selector_t)state;
    return ESP_OK;
}

esp_err_t lua_lvgl_parse_flex_flow(const char *value, lv_flex_flow_t *out_flow)
{
    static const lua_lvgl_enum_entry_t s_flows[] = {
        {"row", LV_FLEX_FLOW_ROW},
        {"column", LV_FLEX_FLOW_COLUMN},
        {"row_wrap", LV_FLEX_FLOW_ROW_WRAP},
        {"row_reverse", LV_FLEX_FLOW_ROW_REVERSE},
        {"row_wrap_reverse", LV_FLEX_FLOW_ROW_WRAP_REVERSE},
        {"column_wrap", LV_FLEX_FLOW_COLUMN_WRAP},
        {"column_reverse", LV_FLEX_FLOW_COLUMN_REVERSE},
        {"column_wrap_reverse", LV_FLEX_FLOW_COLUMN_WRAP_REVERSE},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_flows, value, out_flow, true, LV_FLEX_FLOW_ROW);
    return err;
}

esp_err_t lua_lvgl_parse_flex_align(const char *value, lv_flex_align_t *out_align)
{
    static const lua_lvgl_enum_entry_t s_aligns[] = {
        {"start", LV_FLEX_ALIGN_START},
        {"end", LV_FLEX_ALIGN_END},
        {"center", LV_FLEX_ALIGN_CENTER},
        {"space_evenly", LV_FLEX_ALIGN_SPACE_EVENLY},
        {"space_around", LV_FLEX_ALIGN_SPACE_AROUND},
        {"space_between", LV_FLEX_ALIGN_SPACE_BETWEEN},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_aligns, value, out_align, true, LV_FLEX_ALIGN_START);
    return err;
}

esp_err_t lua_lvgl_parse_grid_align(const char *value, lv_grid_align_t *out_align)
{
    static const lua_lvgl_enum_entry_t s_aligns[] = {
        {"start", LV_GRID_ALIGN_START},
        {"center", LV_GRID_ALIGN_CENTER},
        {"end", LV_GRID_ALIGN_END},
        {"stretch", LV_GRID_ALIGN_STRETCH},
        {"space_evenly", LV_GRID_ALIGN_SPACE_EVENLY},
        {"space_around", LV_GRID_ALIGN_SPACE_AROUND},
        {"space_between", LV_GRID_ALIGN_SPACE_BETWEEN},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_aligns, value, out_align, true, LV_GRID_ALIGN_START);
    return err;
}

esp_err_t lua_lvgl_parse_dir(const char *value, lv_dir_t *out_dir)
{
    static const lua_lvgl_enum_entry_t s_dirs[] = {
        {"none", LV_DIR_NONE},
        {"left", LV_DIR_LEFT},
        {"right", LV_DIR_RIGHT},
        {"top", LV_DIR_TOP},
        {"bottom", LV_DIR_BOTTOM},
        {"hor", LV_DIR_HOR},
        {"ver", LV_DIR_VER},
        {"all", LV_DIR_ALL},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_dirs, value, out_dir, true, LV_DIR_NONE);
    return err;
}

esp_err_t lua_lvgl_parse_scrollbar(const char *value, lv_scrollbar_mode_t *out_mode)
{
    static const lua_lvgl_enum_entry_t s_modes[] = {
        {"auto", LV_SCROLLBAR_MODE_AUTO},
        {"off", LV_SCROLLBAR_MODE_OFF},
        {"on", LV_SCROLLBAR_MODE_ON},
        {"active", LV_SCROLLBAR_MODE_ACTIVE},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_modes, value, out_mode, true, LV_SCROLLBAR_MODE_AUTO);
    return err;
}

esp_err_t lua_lvgl_parse_scroll_snap(const char *value, lv_scroll_snap_t *out_snap)
{
    static const lua_lvgl_enum_entry_t s_snaps[] = {
        {"none", LV_SCROLL_SNAP_NONE},
        {"start", LV_SCROLL_SNAP_START},
        {"end", LV_SCROLL_SNAP_END},
        {"center", LV_SCROLL_SNAP_CENTER},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_snaps, value, out_snap, true, LV_SCROLL_SNAP_NONE);
    return err;
}

esp_err_t lua_lvgl_parse_arc_mode(const char *value, lv_arc_mode_t *out_mode)
{
    static const lua_lvgl_enum_entry_t s_modes[] = {
        {"normal", LV_ARC_MODE_NORMAL},
        {"symmetrical", LV_ARC_MODE_SYMMETRICAL},
        {"symmetric", LV_ARC_MODE_SYMMETRICAL},
        {"reverse", LV_ARC_MODE_REVERSE},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_modes, value, out_mode, true, LV_ARC_MODE_NORMAL);
    return err;
}

esp_err_t lua_lvgl_parse_bar_mode(const char *value, lv_bar_mode_t *out_mode)
{
    static const lua_lvgl_enum_entry_t s_modes[] = {
        {"normal", LV_BAR_MODE_NORMAL},
        {"symmetrical", LV_BAR_MODE_SYMMETRICAL},
        {"symmetric", LV_BAR_MODE_SYMMETRICAL},
        {"range", LV_BAR_MODE_RANGE},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_modes, value, out_mode, true, LV_BAR_MODE_NORMAL);
    return err;
}

esp_err_t lua_lvgl_parse_scale_mode(const char *value, lv_scale_mode_t *out_mode)
{
    static const lua_lvgl_enum_entry_t s_modes[] = {
        {"horizontal_bottom", LV_SCALE_MODE_HORIZONTAL_BOTTOM},
        {"horizontal_top", LV_SCALE_MODE_HORIZONTAL_TOP},
        {"vertical_left", LV_SCALE_MODE_VERTICAL_LEFT},
        {"vertical_right", LV_SCALE_MODE_VERTICAL_RIGHT},
        {"round_inner", LV_SCALE_MODE_ROUND_INNER},
        {"round_outer", LV_SCALE_MODE_ROUND_OUTER},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_modes, value, out_mode, true, LV_SCALE_MODE_HORIZONTAL_BOTTOM);
    return err;
}

esp_err_t lua_lvgl_parse_keyboard_mode(const char *value, lv_keyboard_mode_t *out_mode)
{
    static const lua_lvgl_enum_entry_t s_modes[] = {
        {"text_lower", LV_KEYBOARD_MODE_TEXT_LOWER},
        {"lower", LV_KEYBOARD_MODE_TEXT_LOWER},
        {"text_upper", LV_KEYBOARD_MODE_TEXT_UPPER},
        {"upper", LV_KEYBOARD_MODE_TEXT_UPPER},
        {"special", LV_KEYBOARD_MODE_SPECIAL},
        {"number", LV_KEYBOARD_MODE_NUMBER},
        {"user_1", LV_KEYBOARD_MODE_USER_1},
        {"user_2", LV_KEYBOARD_MODE_USER_2},
        {"user_3", LV_KEYBOARD_MODE_USER_3},
        {"user_4", LV_KEYBOARD_MODE_USER_4},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_modes, value, out_mode, true, LV_KEYBOARD_MODE_TEXT_LOWER);
    return err;
}

esp_err_t lua_lvgl_parse_roller_mode(const char *value, lv_roller_mode_t *out_mode)
{
    static const lua_lvgl_enum_entry_t s_modes[] = {
        {"normal", LV_ROLLER_MODE_NORMAL},
        {"infinite", LV_ROLLER_MODE_INFINITE},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_modes, value, out_mode, true, LV_ROLLER_MODE_NORMAL);
    return err;
}

esp_err_t lua_lvgl_parse_label_long_mode(const char *value, lv_label_long_mode_t *out_mode)
{
    static const lua_lvgl_enum_entry_t s_modes[] = {
        {"wrap", LV_LABEL_LONG_MODE_WRAP},
        {"dot", LV_LABEL_LONG_MODE_DOTS},
        {"scroll", LV_LABEL_LONG_MODE_SCROLL},
        {"scroll_circular", LV_LABEL_LONG_MODE_SCROLL_CIRCULAR},
        {"clip", LV_LABEL_LONG_MODE_CLIP},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_modes, value, out_mode, false, 0);
    return err;
}

esp_err_t lua_lvgl_parse_image_align(const char *value, lv_image_align_t *out_align)
{
    static const lua_lvgl_enum_entry_t s_img_aligns[] = {
        {"default", LV_IMAGE_ALIGN_DEFAULT},
        {"top_left", LV_IMAGE_ALIGN_TOP_LEFT},
        {"top_mid", LV_IMAGE_ALIGN_TOP_MID},
        {"top_right", LV_IMAGE_ALIGN_TOP_RIGHT},
        {"bottom_left", LV_IMAGE_ALIGN_BOTTOM_LEFT},
        {"bottom_mid", LV_IMAGE_ALIGN_BOTTOM_MID},
        {"bottom_right", LV_IMAGE_ALIGN_BOTTOM_RIGHT},
        {"left_mid", LV_IMAGE_ALIGN_LEFT_MID},
        {"right_mid", LV_IMAGE_ALIGN_RIGHT_MID},
        {"center", LV_IMAGE_ALIGN_CENTER},
        {"stretch", LV_IMAGE_ALIGN_STRETCH},
        {"tile", LV_IMAGE_ALIGN_TILE},
        {"contain", LV_IMAGE_ALIGN_CONTAIN},
        {"cover", LV_IMAGE_ALIGN_COVER},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_img_aligns, value, out_align, true, LV_IMAGE_ALIGN_DEFAULT);
    return err;
}

static const lua_lvgl_enum_entry_t s_flag_entries[] = {
    {"hidden", LV_OBJ_FLAG_HIDDEN},
    {"clickable", LV_OBJ_FLAG_CLICKABLE},
    {"click_focusable", LV_OBJ_FLAG_CLICK_FOCUSABLE},
    {"checkable", LV_OBJ_FLAG_CHECKABLE},
    {"scrollable", LV_OBJ_FLAG_SCROLLABLE},
    {"scroll_elastic", LV_OBJ_FLAG_SCROLL_ELASTIC},
    {"scroll_momentum", LV_OBJ_FLAG_SCROLL_MOMENTUM},
    {"scroll_one", LV_OBJ_FLAG_SCROLL_ONE},
    {"scroll_chain_hor", LV_OBJ_FLAG_SCROLL_CHAIN_HOR},
    {"scroll_chain_ver", LV_OBJ_FLAG_SCROLL_CHAIN_VER},
    {"floating", LV_OBJ_FLAG_FLOATING},
    {"ignore_layout", LV_OBJ_FLAG_IGNORE_LAYOUT},
    {"snappable", LV_OBJ_FLAG_SNAPPABLE},
    {"press_lock", LV_OBJ_FLAG_PRESS_LOCK},
    {"event_bubble", LV_OBJ_FLAG_EVENT_BUBBLE},
    {"gesture_bubble", LV_OBJ_FLAG_GESTURE_BUBBLE},
    {"overflow_visible", LV_OBJ_FLAG_OVERFLOW_VISIBLE},
};

esp_err_t lua_lvgl_parse_flag_name(const char *name, lv_obj_flag_t *out_flag)
{
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_flag_entries, name, out_flag, false, 0);
    return err;
}

esp_err_t lua_lvgl_parse_state_name(const char *name, lv_state_t *out_state)
{
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_state_entries, name, out_state, false, 0);
    return err;
}

static void parse_mask_table(lua_State *L, int index, const char *table_name, const char *item_name,
                             const lua_lvgl_enum_entry_t *entries, size_t count,
                             uint32_t *out_set, uint32_t *out_clear)
{
    *out_set = 0;
    *out_clear = 0;
    index = lua_absindex(L, index);
    luaL_checktype(L, index, LUA_TTABLE);
    lua_pushnil(L);
    while (lua_next(L, index)) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            luaL_error(L, "lvgl %s key must be a string", table_name);
        }
        int32_t mask = 0;
        const char *name = lua_tostring(L, -2);
        if (lua_lvgl_lookup_enum(entries, count, name, &mask, false, 0) != ESP_OK) {
            luaL_error(L, "lvgl unknown %s '%s'", item_name, name);
        }
        luaL_checktype(L, -1, LUA_TBOOLEAN);
        if (lua_toboolean(L, -1)) {
            *out_set |= (uint32_t)mask;
        } else {
            *out_clear |= (uint32_t)mask;
        }
        lua_pop(L, 1);
    }
}

void lua_lvgl_parse_flags_table(lua_State *L, int index, lua_lvgl_flags_spec_t *out)
{
    uint32_t set_mask = 0, clear_mask = 0;

    parse_mask_table(L, index, "flags", "flag", s_flag_entries,
                     sizeof(s_flag_entries) / sizeof(s_flag_entries[0]), &set_mask, &clear_mask);
    out->set_mask = (lv_obj_flag_t)set_mask;
    out->clear_mask = (lv_obj_flag_t)clear_mask;
}

void lua_lvgl_parse_states_table(lua_State *L, int index, lua_lvgl_states_spec_t *out)
{
    uint32_t set_mask = 0, clear_mask = 0;

    parse_mask_table(L, index, "states", "state", s_state_entries,
                     sizeof(s_state_entries) / sizeof(s_state_entries[0]), &set_mask, &clear_mask);
    out->set_mask = (lv_state_t)set_mask;
    out->clear_mask = (lv_state_t)clear_mask;
}

void lua_lvgl_parse_flex_table(lua_State *L, int index, lua_lvgl_flex_spec_t *out)
{
    static const char *const flex_fields[] = {"flow", "main", "cross", "track", "grow", NULL};

    memset(out, 0, sizeof(*out));
    index = lua_absindex(L, index);
    luaL_checktype(L, index, LUA_TTABLE);
    lua_lvgl_check_opt_fields(L, index, "flex", LUA_LVGL_OPT_FIELDS(flex_fields));

    if (lua_lvgl_has_field(L, index, "flow")) {
        out->has_flow = true;
        if (lua_lvgl_parse_flex_flow(lua_lvgl_get_opt_string_field(L, index, "flow"), &out->flow) != ESP_OK) {
            luaL_error(L, "lvgl flex flow is invalid");
        }
    }
    if (lua_lvgl_has_field(L, index, "main")) {
        out->has_main = true;
        if (lua_lvgl_parse_flex_align(lua_lvgl_get_opt_string_field(L, index, "main"), &out->main_align) != ESP_OK) {
            luaL_error(L, "lvgl flex main align is invalid");
        }
    }
    if (lua_lvgl_has_field(L, index, "cross")) {
        out->has_cross = true;
        if (lua_lvgl_parse_flex_align(lua_lvgl_get_opt_string_field(L, index, "cross"), &out->cross_align) != ESP_OK) {
            luaL_error(L, "lvgl flex cross align is invalid");
        }
    }
    if (lua_lvgl_has_field(L, index, "track")) {
        out->has_track = true;
        if (lua_lvgl_parse_flex_align(lua_lvgl_get_opt_string_field(L, index, "track"), &out->track_align) != ESP_OK) {
            luaL_error(L, "lvgl flex track align is invalid");
        }
    }
    if (lua_lvgl_has_field(L, index, "grow")) {
        int grow = lua_lvgl_get_opt_int_field(L, index, "grow", 0);
        if (grow < 0 || grow > 255) {
            luaL_error(L, "lvgl flex grow must be in [0, 255]");
        }
        out->has_grow = true;
        out->grow = (uint8_t)grow;
    }
}

static bool parse_grid_track_safe(lua_State *L, int index, int32_t *out, char *err, size_t err_sz)
{
    if (lua_isinteger(L, index)) {
        *out = (int32_t)lua_tointeger(L, index);
        return true;
    }
    if (lua_type(L, index) == LUA_TSTRING) {
        const char *value = lua_tostring(L, index);
        if (strcmp(value, "content") == 0) {
            *out = LV_GRID_CONTENT;
            return true;
        }
        if (strcmp(value, "fr") == 0) {
            *out = LV_GRID_FR(1);
            return true;
        }
        char *end = NULL;
        long fr = strtol(value, &end, 10);
        if (end && end != value && strcmp(end, "fr") == 0 && fr >= 1 && fr <= 100) {
            *out = LV_GRID_FR((int32_t)fr);
            return true;
        }
    }
    snprintf(err, err_sz, "lvgl grid track must be an integer, 'fr', '<N>fr', or 'content'");
    return false;
}

static bool build_grid_tracks_safe(lua_State *L, int opts_index, const char *field, int32_t **out_tracks,
                                   char *err, size_t err_sz)
{
    *out_tracks = NULL;
    lua_getfield(L, opts_index, field);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        snprintf(err, err_sz, "lvgl grid option '%s' must be a table", field);
        return false;
    }

    size_t count = lua_rawlen(L, -1);
    if (count == 0) {
        lua_pop(L, 1);
        snprintf(err, err_sz, "lvgl grid option '%s' must not be empty", field);
        return false;
    }
    int32_t *tracks = (int32_t *)calloc(count + 1, sizeof(*tracks));
    if (!tracks) {
        lua_pop(L, 1);
        snprintf(err, err_sz, "lvgl grid descriptor allocation failed");
        return false;
    }
    for (size_t i = 1; i <= count; i++) {
        lua_rawgeti(L, -1, (lua_Integer)i);
        if (!parse_grid_track_safe(L, -1, &tracks[i - 1], err, err_sz)) {
            free(tracks);
            lua_pop(L, 2);
            return false;
        }
        lua_pop(L, 1);
    }
    tracks[count] = LV_GRID_TEMPLATE_LAST;
    lua_pop(L, 1);
    *out_tracks = tracks;
    return true;
}

static const char *const s_grid_fields[] = {"cols", "rows", "col_align", "row_align", NULL};

bool lua_lvgl_parse_grid_table_safe(lua_State *L, int index, lua_lvgl_grid_spec_t *out, char *err, size_t err_sz)
{
    memset(out, 0, sizeof(*out));
    index = lua_absindex(L, index);
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl grid option must be a table");
        return false;
    }
    if (!check_opt_fields_safe(L, index, "grid", LUA_LVGL_OPT_FIELDS(s_grid_fields), err, err_sz)) {
        return false;
    }

    lua_getfield(L, index, "col_align");
    if (!lua_isnil(L, -1)) {
        out->has_col_align = true;
        if (lua_type(L, -1) != LUA_TSTRING || lua_lvgl_parse_grid_align(lua_tostring(L, -1), &out->col_align) != ESP_OK) {
            lua_pop(L, 1);
            snprintf(err, err_sz, "lvgl grid col_align is invalid");
            return false;
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, index, "row_align");
    if (!lua_isnil(L, -1)) {
        out->has_row_align = true;
        if (lua_type(L, -1) != LUA_TSTRING || lua_lvgl_parse_grid_align(lua_tostring(L, -1), &out->row_align) != ESP_OK) {
            lua_pop(L, 1);
            snprintf(err, err_sz, "lvgl grid row_align is invalid");
            return false;
        }
    }
    lua_pop(L, 1);

    if (!build_grid_tracks_safe(L, index, "cols", &out->cols, err, err_sz)) {
        return false;
    }
    if (!build_grid_tracks_safe(L, index, "rows", &out->rows, err, err_sz)) {
        free(out->cols);
        out->cols = NULL;
        return false;
    }
    return true;
}

void lua_lvgl_parse_grid_table(lua_State *L, int index, lua_lvgl_grid_spec_t *out)
{
    char err[160] = {0};

    if (!lua_lvgl_parse_grid_table_safe(L, index, out, err, sizeof(err))) {
        luaL_error(L, "%s", err);
    }
}

void lua_lvgl_parse_grid_cell_table(lua_State *L, int index, lua_lvgl_grid_cell_spec_t *out)
{
    static const char *const cell_fields[] = {"col", "row", "col_span", "row_span", "col_align", "row_align", NULL};

    memset(out, 0, sizeof(*out));
    index = lua_absindex(L, index);
    luaL_checktype(L, index, LUA_TTABLE);
    lua_lvgl_check_opt_fields(L, index, "grid cell", LUA_LVGL_OPT_FIELDS(cell_fields));

    out->col = lua_lvgl_get_opt_int_field(L, index, "col", 1);
    out->row = lua_lvgl_get_opt_int_field(L, index, "row", 1);
    out->col_span = lua_lvgl_get_opt_int_field(L, index, "col_span", 1);
    out->row_span = lua_lvgl_get_opt_int_field(L, index, "row_span", 1);
    if (out->col < 1 || out->row < 1 || out->col_span < 1 || out->row_span < 1 ||
            lua_lvgl_parse_grid_align(lua_lvgl_get_opt_string_field(L, index, "col_align"), &out->col_align) != ESP_OK ||
            lua_lvgl_parse_grid_align(lua_lvgl_get_opt_string_field(L, index, "row_align"), &out->row_align) != ESP_OK) {
        luaL_error(L, "lvgl grid cell option is invalid");
    }
}

void lua_lvgl_parse_scroll_table(lua_State *L, int index, lua_lvgl_scroll_spec_t *out)
{
    static const char *const scroll_fields[] = {"dir", "scrollbar", "snap_x", "snap_y", NULL};

    memset(out, 0, sizeof(*out));
    index = lua_absindex(L, index);
    luaL_checktype(L, index, LUA_TTABLE);
    lua_lvgl_check_opt_fields(L, index, "scroll", LUA_LVGL_OPT_FIELDS(scroll_fields));

    if (lua_lvgl_has_field(L, index, "dir")) {
        out->has_dir = true;
        if (lua_lvgl_parse_dir(lua_lvgl_get_opt_string_field(L, index, "dir"), &out->dir) != ESP_OK) {
            luaL_error(L, "lvgl scroll dir is invalid");
        }
    }
    if (lua_lvgl_has_field(L, index, "scrollbar")) {
        out->has_scrollbar = true;
        if (lua_lvgl_parse_scrollbar(lua_lvgl_get_opt_string_field(L, index, "scrollbar"), &out->scrollbar) != ESP_OK) {
            luaL_error(L, "lvgl scroll scrollbar is invalid");
        }
    }
    if (lua_lvgl_has_field(L, index, "snap_x")) {
        out->has_snap_x = true;
        if (lua_lvgl_parse_scroll_snap(lua_lvgl_get_opt_string_field(L, index, "snap_x"), &out->snap_x) != ESP_OK) {
            luaL_error(L, "lvgl scroll snap_x is invalid");
        }
    }
    if (lua_lvgl_has_field(L, index, "snap_y")) {
        out->has_snap_y = true;
        if (lua_lvgl_parse_scroll_snap(lua_lvgl_get_opt_string_field(L, index, "snap_y"), &out->snap_y) != ESP_OK) {
            luaL_error(L, "lvgl scroll snap_y is invalid");
        }
    }
}

static bool build_options_string_arg_safe(lua_State *L, int index, char **out_str, char *err, size_t err_sz)
{
    char *result = NULL;
    index = lua_absindex(L, index);
    *out_str = NULL;

    if (lua_type(L, index) == LUA_TSTRING) {
        const char *text = lua_tostring(L, index);
        size_t len = strlen(text);
        result = (char *)malloc(len + 1);
        if (!result) {
            snprintf(err, err_sz, "lvgl options allocation failed");
            return false;
        }
        memcpy(result, text, len + 1);
        *out_str = result;
        return true;
    }
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl options must be a string or table");
        return false;
    }

    size_t count = lua_rawlen(L, index);
    size_t total = 1;
    for (size_t i = 1; i <= count; i++) {
        lua_rawgeti(L, index, (lua_Integer)i);
        if (lua_type(L, -1) != LUA_TSTRING) {
            lua_pop(L, 1);
            snprintf(err, err_sz, "lvgl options entries must be strings");
            return false;
        }
        total += strlen(lua_tostring(L, -1)) + (i > 1 ? 1 : 0);
        lua_pop(L, 1);
    }

    result = (char *)malloc(total);
    if (!result) {
        snprintf(err, err_sz, "lvgl options allocation failed");
        return false;
    }
    result[0] = '\0';
    for (size_t i = 1; i <= count; i++) {
        lua_rawgeti(L, index, (lua_Integer)i);
        if (i > 1) {
            strcat(result, "\n");
        }
        strcat(result, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    *out_str = result;
    return true;
}

char *lua_lvgl_build_options_string_arg(lua_State *L, int index)
{
    char *result = NULL;
    char err[160] = {0};

    if (!build_options_string_arg_safe(L, index, &result, err, sizeof(err))) {
        luaL_error(L, "%s", err);
    }
    return result;
}

bool lua_lvgl_build_options_string_safe(lua_State *L, int opts_index, const char *field, char **out_str,
                                        char *err, size_t err_sz)
{
    *out_str = NULL;
    lua_getfield(L, opts_index, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return true;
    }
    bool ok = build_options_string_arg_safe(L, -1, out_str, err, err_sz);
    lua_pop(L, 1);
    return ok;
}

static const char *const s_common_fields[] = {
    "x", "y", "w", "h", "align", "ext_click_area",
    "style", "flex", "grid", "grid_cell", "scroll", "flags", "states", "on",
    NULL,
};

bool lua_lvgl_begin_opts(lua_State *L, int index, const char *widget, const char *const *widget_fields)
{
    if (!lua_lvgl_opt_table(L, index)) {
        return false;
    }
    lua_lvgl_check_opt_fields(L, lua_absindex(L, index), widget, LUA_LVGL_OPT_FIELDS(s_common_fields, widget_fields));
    return true;
}

void lua_lvgl_parse_common_opts_only(lua_State *L, int index, lua_lvgl_common_opts_t *out)
{
    enum {
        ALLOC_STYLE = 1U << 0,
        ALLOC_GRID  = 1U << 1,
        ALLOC_ON    = 1U << 2,
    };
    unsigned seen_alloc = 0;

    memset(out, 0, sizeof(*out));
    if (!lua_lvgl_opt_table(L, index)) {
        return;
    }
    index = lua_absindex(L, index);
    out->has_opts = true;

    /* Single pass over present keys; defer allocating fields until non-allocating fields succeed. */
    lua_pushnil(L);
    while (lua_next(L, index)) {
        const char *key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : NULL;
        int val_idx = lua_gettop(L);

        if (!key || lua_isnil(L, val_idx)) {
            lua_pop(L, 1);
            continue;
        }
        if (strcmp(key, "x") == 0) {
            if (!lua_isinteger(L, val_idx)) {
                luaL_error(L, "lvgl option 'x' must be an integer");
            }
            out->has_pos = true;
            out->x = (int)lua_tointeger(L, val_idx);
        } else if (strcmp(key, "y") == 0) {
            if (!lua_isinteger(L, val_idx)) {
                luaL_error(L, "lvgl option 'y' must be an integer");
            }
            out->has_pos = true;
            out->y = (int)lua_tointeger(L, val_idx);
        } else if (strcmp(key, "w") == 0) {
            out->has_w = true;
            out->w = lua_lvgl_parse_coord(L, val_idx, "w", false);
        } else if (strcmp(key, "h") == 0) {
            out->has_h = true;
            out->h = lua_lvgl_parse_coord(L, val_idx, "h", false);
        } else if (strcmp(key, "ext_click_area") == 0) {
            if (!lua_isinteger(L, val_idx)) {
                luaL_error(L, "lvgl option 'ext_click_area' must be an integer");
            }
            lua_Integer area = lua_tointeger(L, val_idx);
            if (area < 0 || area > LV_COORD_MAX) {
                luaL_error(L, "lvgl option 'ext_click_area' must be a non-negative integer");
            }
            out->has_ext_click_area = true;
            out->ext_click_area = (int32_t)area;
        } else if (strcmp(key, "align") == 0) {
            if (lua_type(L, val_idx) != LUA_TSTRING) {
                luaL_error(L, "lvgl option 'align' must be a string");
            }
            if (lua_lvgl_parse_align(lua_tostring(L, val_idx), &out->align) != ESP_OK) {
                luaL_error(L, "lvgl align must be top_left, top_mid, top_right, bottom_left, bottom_mid, bottom_right, left_mid, right_mid, or center");
            }
            out->has_align = true;
        } else if (strcmp(key, "flags") == 0) {
            lua_lvgl_parse_flags_table(L, val_idx, &out->flags);
        } else if (strcmp(key, "states") == 0) {
            lua_lvgl_parse_states_table(L, val_idx, &out->states);
        } else if (strcmp(key, "flex") == 0) {
            out->has_flex = true;
            lua_lvgl_parse_flex_table(L, val_idx, &out->flex);
        } else if (strcmp(key, "grid_cell") == 0) {
            out->has_grid_cell = true;
            lua_lvgl_parse_grid_cell_table(L, val_idx, &out->grid_cell);
        } else if (strcmp(key, "scroll") == 0) {
            out->has_scroll = true;
            lua_lvgl_parse_scroll_table(L, val_idx, &out->scroll);
        } else if (strcmp(key, "style") == 0) {
            seen_alloc |= ALLOC_STYLE;
        } else if (strcmp(key, "grid") == 0) {
            seen_alloc |= ALLOC_GRID;
        } else if (strcmp(key, "on") == 0) {
            seen_alloc |= ALLOC_ON;
        }
        lua_pop(L, 1);
    }

    if (seen_alloc == 0) {
        return;
    }
    char err[160] = {0};
    if (seen_alloc & ALLOC_STYLE) {
        lua_getfield(L, index, "style");
        bool ok = lua_lvgl_parse_style_list_safe(L, -1, &out->styles, err, sizeof(err));
        lua_pop(L, 1);
        if (!ok) {
            lua_lvgl_free_common_opts(L, out);
            luaL_error(L, "%s", err);
        }
    }
    if (seen_alloc & ALLOC_GRID) {
        out->has_grid = true;
        lua_getfield(L, index, "grid");
        bool ok = lua_lvgl_parse_grid_table_safe(L, -1, &out->grid, err, sizeof(err));
        lua_pop(L, 1);
        if (!ok) {
            lua_lvgl_free_common_opts(L, out);
            luaL_error(L, "%s", err);
        }
    }
    if (seen_alloc & ALLOC_ON) {
        lua_getfield(L, index, "on");
        bool ok = lua_lvgl_parse_event_bindings_safe(L, -1, &out->event_bindings, err, sizeof(err));
        lua_pop(L, 1);
        if (!ok) {
            lua_lvgl_free_common_opts(L, out);
            luaL_error(L, "%s", err);
        }
    }
}

void lua_lvgl_parse_common_opts(lua_State *L, int index, const char *widget, const char *const *widget_fields, lua_lvgl_common_opts_t *out)
{
    if (!lua_lvgl_begin_opts(L, index, widget, widget_fields)) {
        memset(out, 0, sizeof(*out));
        return;
    }
    lua_lvgl_parse_common_opts_only(L, index, out);
}

void lua_lvgl_free_common_opts(lua_State *L, lua_lvgl_common_opts_t *opts)
{
    if (!opts) {
        return;
    }
    lua_lvgl_free_style_list(&opts->styles);
    free(opts->grid.cols);
    opts->grid.cols = NULL;
    free(opts->grid.rows);
    opts->grid.rows = NULL;
    lua_lvgl_free_event_bindings(L, opts->event_bindings);
    opts->event_bindings = NULL;
}

void lua_lvgl_apply_common_opts_locked(lua_lvgl_state_t *lv, lua_lvgl_obj_record_t *record, lua_lvgl_common_opts_t *opts, const char **out_error)
{
    lv_obj_t *obj = record->obj;

    if (!opts || !opts->has_opts) {
        return;
    }
    if (opts->has_w) {
        lv_obj_set_width(obj, opts->w);
    }
    if (opts->has_h) {
        lv_obj_set_height(obj, opts->h);
    }
    if (opts->has_align) {
        lv_obj_align(obj, opts->align, opts->x, opts->y);
    } else if (opts->has_pos) {
        lv_obj_align(obj, LV_ALIGN_TOP_LEFT, opts->x, opts->y);
    }
    if (opts->has_ext_click_area) {
        lv_obj_set_ext_click_area(obj, opts->ext_click_area);
    }
    if (opts->flags.set_mask) {
        lv_obj_add_flag(obj, opts->flags.set_mask);
    }
    if (opts->flags.clear_mask) {
        lv_obj_remove_flag(obj, opts->flags.clear_mask);
    }
    if (opts->states.set_mask) {
        lv_obj_add_state(obj, opts->states.set_mask);
    }
    if (opts->states.clear_mask) {
        lv_obj_remove_state(obj, opts->states.clear_mask);
    }
    if (opts->has_flex) {
        lua_lvgl_apply_flex_spec_locked(obj, &opts->flex);
    }
    if (opts->has_grid) {
        lua_lvgl_apply_grid_spec_locked(record, &opts->grid);
    }
    if (opts->has_grid_cell) {
        lua_lvgl_apply_grid_cell_spec_locked(obj, &opts->grid_cell);
    }
    if (opts->has_scroll) {
        lua_lvgl_apply_scroll_spec_locked(obj, &opts->scroll);
    }
    if (!lua_lvgl_apply_style_list_locked(lv, obj, &opts->styles, out_error)) {
        return;
    }
    if (opts->event_bindings) {
        if (record->type == LUA_LVGL_OBJ_CONTAINER && !(opts->flags.clear_mask & LV_OBJ_FLAG_CLICKABLE)) {
            for (const lua_lvgl_event_binding_t *b = opts->event_bindings; b != NULL; b = b->next) {
                if (lua_lvgl_is_pointer_event(b->code)) {
                    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
                    break;
                }
            }
        }
        lua_lvgl_attach_event_bindings_locked(record, opts->event_bindings);
        opts->event_bindings = NULL;
    }
}
