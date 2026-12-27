/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"
#include <assert.h>
#include <ctype.h>

typedef enum {
    SP_BG_COLOR = 0,
    SP_BG_OPA,
    SP_BG_GRAD_COLOR,
    SP_BG_GRAD_DIR,
    SP_BG_MAIN_STOP,
    SP_BG_GRAD_STOP,
    SP_OPA,
    SP_RADIUS,
    SP_CLIP_CORNER,
    SP_BORDER_COLOR,
    SP_BORDER_WIDTH,
    SP_BORDER_OPA,
    SP_BORDER_SIDE,
    SP_PAD,
    SP_PAD_TOP,
    SP_PAD_BOTTOM,
    SP_PAD_LEFT,
    SP_PAD_RIGHT,
    SP_PAD_ROW,
    SP_PAD_COLUMN,
    SP_SHADOW_WIDTH,
    SP_SHADOW_COLOR,
    SP_SHADOW_OPA,
    SP_SHADOW_OFFSET_X,
    SP_SHADOW_OFFSET_Y,
    SP_SHADOW_SPREAD,
    SP_OUTLINE_WIDTH,
    SP_OUTLINE_COLOR,
    SP_OUTLINE_OPA,
    SP_OUTLINE_PAD,
    SP_TEXT_COLOR,
    SP_TEXT_OPA,
    SP_TEXT_ALIGN,
    SP_TEXT_LINE_SPACE,
    SP_TEXT_LETTER_SPACE,
    SP_TEXT_DECOR,
    SP_FONT,
    SP_LINE_COLOR,
    SP_LINE_WIDTH,
    SP_LINE_OPA,
    SP_LINE_ROUNDED,
    SP_LINE_DASH_WIDTH,
    SP_LINE_DASH_GAP,
    SP_ARC_COLOR,
    SP_ARC_WIDTH,
    SP_ARC_OPA,
    SP_ARC_ROUNDED,
    SP_IMAGE_OPA,
    SP_IMAGE_RECOLOR,
    SP_IMAGE_RECOLOR_OPA,
    SP_W,
    SP_H,
    SP_MIN_WIDTH,
    SP_MAX_WIDTH,
    SP_MIN_HEIGHT,
    SP_MAX_HEIGHT,
    SP_TRANSFORM_PIVOT_X,
    SP_TRANSFORM_PIVOT_Y,
    SP_TRANSFORM_ROTATION,
    SP_TRANSFORM_SCALE,
    SP_TRANSLATE_X,
    SP_TRANSLATE_Y,
} lua_lvgl_style_prop_id_t;

#define SP_BIT(id) (UINT64_C(1) << (id))

typedef enum {
    SV_COLOR,
    SV_OPA,
    SV_INT,
    SV_BOOL,
    SV_DIM,
    SV_SIGNED_DIM,
    SV_GRAD_DIR,
    SV_BORDER_SIDE,
    SV_TEXT_ALIGN,
    SV_TEXT_DECOR,
    SV_FONT,
} lua_lvgl_style_val_kind_t;

typedef struct {
    bool present;
    lv_style_prop_t props[LUA_LVGL_MAX_TRANSITION_PROPS + 1];
    uint32_t duration;
    uint32_t delay;
    lv_anim_path_cb_t easing;
} lua_lvgl_transition_spec_t;

typedef struct {
    const char *name;
    uint8_t id;
    uint8_t kind;
    uint8_t lv_prop;
    uint16_t offset;
} lua_lvgl_style_prop_desc_t;

#define S_OFF(field) ((uint16_t)offsetof(lua_lvgl_style_spec_t, field))

/* Strictly sorted by ASCII name for binary search; 'pad' precedes 'pad_*' so side props apply after it. */
static const lua_lvgl_style_prop_desc_t s_style_props[] = {
    {"arc_color",         SP_ARC_COLOR,         SV_COLOR,       LV_STYLE_ARC_COLOR,         S_OFF(arc_color)},
    {"arc_opa",           SP_ARC_OPA,           SV_OPA,         LV_STYLE_ARC_OPA,           S_OFF(arc_opa)},
    {"arc_rounded",       SP_ARC_ROUNDED,       SV_BOOL,        LV_STYLE_ARC_ROUNDED,       S_OFF(arc_rounded)},
    {"arc_width",         SP_ARC_WIDTH,         SV_INT,         LV_STYLE_ARC_WIDTH,         S_OFF(arc_width)},
    {"bg_color",          SP_BG_COLOR,          SV_COLOR,       LV_STYLE_BG_COLOR,          S_OFF(bg_color)},
    {"bg_grad_color",     SP_BG_GRAD_COLOR,     SV_COLOR,       LV_STYLE_BG_GRAD_COLOR,     S_OFF(bg_grad_color)},
    {"bg_grad_dir",       SP_BG_GRAD_DIR,       SV_GRAD_DIR,    LV_STYLE_BG_GRAD_DIR,       S_OFF(bg_grad_dir)},
    {"bg_grad_stop",      SP_BG_GRAD_STOP,      SV_INT,         LV_STYLE_BG_GRAD_STOP,      S_OFF(bg_grad_stop)},
    {"bg_main_stop",      SP_BG_MAIN_STOP,      SV_INT,         LV_STYLE_BG_MAIN_STOP,      S_OFF(bg_main_stop)},
    {"bg_opa",            SP_BG_OPA,            SV_OPA,         LV_STYLE_BG_OPA,            S_OFF(bg_opa)},
    {"border_color",      SP_BORDER_COLOR,      SV_COLOR,       LV_STYLE_BORDER_COLOR,      S_OFF(border_color)},
    {"border_opa",        SP_BORDER_OPA,        SV_OPA,         LV_STYLE_BORDER_OPA,        S_OFF(border_opa)},
    {"border_side",       SP_BORDER_SIDE,       SV_BORDER_SIDE, LV_STYLE_BORDER_SIDE,       S_OFF(border_side)},
    {"border_width",      SP_BORDER_WIDTH,      SV_INT,         LV_STYLE_BORDER_WIDTH,      S_OFF(border_width)},
    {"clip_corner",       SP_CLIP_CORNER,       SV_BOOL,        LV_STYLE_CLIP_CORNER,       S_OFF(clip_corner)},
    {"font",              SP_FONT,              SV_FONT,        LV_STYLE_TEXT_FONT,         S_OFF(font_ud)},
    {"h",                 SP_H,                 SV_DIM,         LV_STYLE_HEIGHT,            S_OFF(h)},
    {"image_opa",         SP_IMAGE_OPA,         SV_OPA,         LV_STYLE_IMAGE_OPA,         S_OFF(image_opa)},
    {"image_recolor",     SP_IMAGE_RECOLOR,     SV_COLOR,       LV_STYLE_IMAGE_RECOLOR,     S_OFF(image_recolor)},
    {"image_recolor_opa", SP_IMAGE_RECOLOR_OPA, SV_OPA,         LV_STYLE_IMAGE_RECOLOR_OPA, S_OFF(image_recolor_opa)},
    {"line_color",        SP_LINE_COLOR,        SV_COLOR,       LV_STYLE_LINE_COLOR,        S_OFF(line_color)},
    {"line_dash_gap",     SP_LINE_DASH_GAP,     SV_INT,         LV_STYLE_LINE_DASH_GAP,     S_OFF(line_dash_gap)},
    {"line_dash_width",   SP_LINE_DASH_WIDTH,   SV_INT,         LV_STYLE_LINE_DASH_WIDTH,   S_OFF(line_dash_width)},
    {"line_opa",          SP_LINE_OPA,          SV_OPA,         LV_STYLE_LINE_OPA,          S_OFF(line_opa)},
    {"line_rounded",      SP_LINE_ROUNDED,      SV_BOOL,        LV_STYLE_LINE_ROUNDED,      S_OFF(line_rounded)},
    {"line_width",        SP_LINE_WIDTH,        SV_INT,         LV_STYLE_LINE_WIDTH,        S_OFF(line_width)},
    {"max_height",        SP_MAX_HEIGHT,        SV_DIM,         LV_STYLE_MAX_HEIGHT,        S_OFF(max_height)},
    {"max_width",         SP_MAX_WIDTH,         SV_DIM,         LV_STYLE_MAX_WIDTH,         S_OFF(max_width)},
    {"min_height",        SP_MIN_HEIGHT,        SV_DIM,         LV_STYLE_MIN_HEIGHT,        S_OFF(min_height)},
    {"min_width",         SP_MIN_WIDTH,         SV_DIM,         LV_STYLE_MIN_WIDTH,         S_OFF(min_width)},
    {"opa",               SP_OPA,               SV_OPA,         LV_STYLE_OPA,               S_OFF(opa)},
    {"outline_color",     SP_OUTLINE_COLOR,     SV_COLOR,       LV_STYLE_OUTLINE_COLOR,     S_OFF(outline_color)},
    {"outline_opa",       SP_OUTLINE_OPA,       SV_OPA,         LV_STYLE_OUTLINE_OPA,       S_OFF(outline_opa)},
    {"outline_pad",       SP_OUTLINE_PAD,       SV_INT,         LV_STYLE_OUTLINE_PAD,       S_OFF(outline_pad)},
    {"outline_width",     SP_OUTLINE_WIDTH,     SV_INT,         LV_STYLE_OUTLINE_WIDTH,     S_OFF(outline_width)},
    {"pad",               SP_PAD,               SV_INT,         LV_STYLE_PROP_INV,          S_OFF(pad)},
    {"pad_bottom",        SP_PAD_BOTTOM,        SV_INT,         LV_STYLE_PAD_BOTTOM,        S_OFF(pad_bottom)},
    {"pad_column",        SP_PAD_COLUMN,        SV_INT,         LV_STYLE_PAD_COLUMN,        S_OFF(pad_column)},
    {"pad_left",          SP_PAD_LEFT,          SV_INT,         LV_STYLE_PAD_LEFT,          S_OFF(pad_left)},
    {"pad_right",         SP_PAD_RIGHT,         SV_INT,         LV_STYLE_PAD_RIGHT,         S_OFF(pad_right)},
    {"pad_row",           SP_PAD_ROW,           SV_INT,         LV_STYLE_PAD_ROW,           S_OFF(pad_row)},
    {"pad_top",           SP_PAD_TOP,           SV_INT,         LV_STYLE_PAD_TOP,           S_OFF(pad_top)},
    {"radius",            SP_RADIUS,            SV_INT,         LV_STYLE_RADIUS,            S_OFF(radius)},
    {"shadow_color",      SP_SHADOW_COLOR,      SV_COLOR,       LV_STYLE_SHADOW_COLOR,      S_OFF(shadow_color)},
    {"shadow_offset_x",   SP_SHADOW_OFFSET_X,   SV_INT,         LV_STYLE_SHADOW_OFFSET_X,   S_OFF(shadow_offset_x)},
    {"shadow_offset_y",   SP_SHADOW_OFFSET_Y,   SV_INT,         LV_STYLE_SHADOW_OFFSET_Y,   S_OFF(shadow_offset_y)},
    {"shadow_opa",        SP_SHADOW_OPA,        SV_OPA,         LV_STYLE_SHADOW_OPA,        S_OFF(shadow_opa)},
    {"shadow_spread",     SP_SHADOW_SPREAD,     SV_INT,         LV_STYLE_SHADOW_SPREAD,     S_OFF(shadow_spread)},
    {"shadow_width",      SP_SHADOW_WIDTH,      SV_INT,         LV_STYLE_SHADOW_WIDTH,      S_OFF(shadow_width)},
    {"text_align",        SP_TEXT_ALIGN,        SV_TEXT_ALIGN,  LV_STYLE_TEXT_ALIGN,        S_OFF(text_align)},
    {"text_color",        SP_TEXT_COLOR,        SV_COLOR,       LV_STYLE_TEXT_COLOR,        S_OFF(text_color)},
    {"text_decor",        SP_TEXT_DECOR,        SV_TEXT_DECOR,  LV_STYLE_TEXT_DECOR,        S_OFF(text_decor)},
    {"text_letter_space", SP_TEXT_LETTER_SPACE, SV_INT,         LV_STYLE_TEXT_LETTER_SPACE, S_OFF(text_letter_space)},
    {"text_line_space",   SP_TEXT_LINE_SPACE,   SV_INT,         LV_STYLE_TEXT_LINE_SPACE,   S_OFF(text_line_space)},
    {"text_opa",           SP_TEXT_OPA,           SV_OPA,         LV_STYLE_TEXT_OPA,           S_OFF(text_opa)},
    {"transform_pivot_x",  SP_TRANSFORM_PIVOT_X,  SV_SIGNED_DIM,  LV_STYLE_TRANSFORM_PIVOT_X,  S_OFF(transform_pivot_x)},
    {"transform_pivot_y",  SP_TRANSFORM_PIVOT_Y,  SV_SIGNED_DIM,  LV_STYLE_TRANSFORM_PIVOT_Y,  S_OFF(transform_pivot_y)},
    {"transform_rotation", SP_TRANSFORM_ROTATION, SV_INT,         LV_STYLE_TRANSFORM_ROTATION, S_OFF(transform_rotation)},
    {"transform_scale",    SP_TRANSFORM_SCALE,    SV_INT,         LV_STYLE_PROP_INV,           S_OFF(transform_scale)},
    {"translate_x",        SP_TRANSLATE_X,        SV_SIGNED_DIM,  LV_STYLE_TRANSLATE_X,        S_OFF(translate_x)},
    {"translate_y",        SP_TRANSLATE_Y,        SV_SIGNED_DIM,  LV_STYLE_TRANSLATE_Y,        S_OFF(translate_y)},
    {"w",                  SP_W,                  SV_DIM,         LV_STYLE_WIDTH,              S_OFF(w)},
};

static const lua_lvgl_style_prop_desc_t *find_style_prop(const char *name)
{
    if (!name) {
        return NULL;
    }
    size_t lo = 0;
    size_t hi = sizeof(s_style_props) / sizeof(s_style_props[0]);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int cmp = strcmp(name, s_style_props[mid].name);
        if (cmp == 0) {
            return &s_style_props[mid];
        }
        if (cmp < 0) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return NULL;
}

bool lua_lvgl_is_style_field_name(const char *name)
{
    return find_style_prop(name) != NULL;
}

static bool parse_bitmask_enum_safe(lua_State *L, int val_idx, const char *prop_name,
                                    const lua_lvgl_enum_entry_t *entries, size_t count,
                                    int32_t *out_mask, char *err, size_t err_sz)
{
    int32_t mask = 0;

    if (lua_type(L, val_idx) == LUA_TSTRING) {
        if (lua_lvgl_lookup_enum(entries, count, lua_tostring(L, val_idx), &mask, false, 0) != ESP_OK) {
            snprintf(err, err_sz, "lvgl style '%s' is invalid", prop_name);
            return false;
        }
        *out_mask = mask;
        return true;
    }
    if (lua_istable(L, val_idx)) {
        size_t n = lua_rawlen(L, val_idx);
        for (size_t i = 1; i <= n; i++) {
            int32_t one = 0;
            lua_rawgeti(L, val_idx, (lua_Integer)i);
            const char *s = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
            bool ok = s && lua_lvgl_lookup_enum(entries, count, s, &one, false, 0) == ESP_OK;
            lua_pop(L, 1);
            if (!ok) {
                snprintf(err, err_sz, "lvgl style '%s' is invalid", prop_name);
                return false;
            }
            mask |= one;
        }
        *out_mask = mask;
        return true;
    }
    snprintf(err, err_sz, "lvgl style '%s' must be a string or table", prop_name);
    return false;
}

static bool parse_dim_safe(lua_State *L, int index, const char *field, int32_t *out, char *err, size_t err_sz)
{
    if (lua_isinteger(L, index)) {
        lua_Integer v = lua_tointeger(L, index);
        if (v < 0 || v > LV_COORD_MAX) {
            snprintf(err, err_sz, "lvgl style '%s' must be a non-negative integer", field);
            return false;
        }
        *out = (int32_t)v;
        return true;
    }
    if (lua_type(L, index) == LUA_TSTRING) {
        const char *str = lua_tostring(L, index);
        if (strcmp(str, "content") == 0) {
            *out = LV_SIZE_CONTENT;
            return true;
        }
        char *end = NULL;
        long pct = strtol(str, &end, 10);
        if (end && end != str && strcmp(end, "%") == 0 && pct >= 0 && pct <= 1000) {
            *out = LV_PCT((int32_t)pct);
            return true;
        }
    }
    snprintf(err, err_sz, "lvgl style '%s' must be an integer, 'content', or '<N>%%'", field);
    return false;
}

static bool parse_signed_dim_safe(lua_State *L, int index, const char *field, int32_t *out, char *err, size_t err_sz)
{
    if (lua_isinteger(L, index)) {
        lua_Integer v = lua_tointeger(L, index);
        if (v < -LV_COORD_MAX || v > LV_COORD_MAX) {
            snprintf(err, err_sz, "lvgl style '%s' is out of coordinate range", field);
            return false;
        }
        *out = (int32_t)v;
        return true;
    }
    if (lua_type(L, index) == LUA_TSTRING) {
        const char *str = lua_tostring(L, index);
        char *end = NULL;
        long pct = strtol(str, &end, 10);
        if (end && end != str && strcmp(end, "%") == 0 && pct >= -1000 && pct <= 1000) {
            *out = LV_PCT((int32_t)pct);
            return true;
        }
    }
    snprintf(err, err_sz, "lvgl style '%s' must be an integer or '<N>%%'", field);
    return false;
}

static bool color_companion_opa(lua_lvgl_style_prop_id_t id, lua_lvgl_style_prop_id_t *out_opa_id, size_t *out_opa_off)
{
    static const struct {
        lua_lvgl_style_prop_id_t color_id;
        lua_lvgl_style_prop_id_t opa_id;
        size_t opa_offset;
    } s_pairs[] = {
        {SP_BG_COLOR, SP_BG_OPA, S_OFF(bg_opa)},
        {SP_BORDER_COLOR, SP_BORDER_OPA, S_OFF(border_opa)},
        {SP_SHADOW_COLOR, SP_SHADOW_OPA, S_OFF(shadow_opa)},
        {SP_OUTLINE_COLOR, SP_OUTLINE_OPA, S_OFF(outline_opa)},
        {SP_TEXT_COLOR, SP_TEXT_OPA, S_OFF(text_opa)},
        {SP_LINE_COLOR, SP_LINE_OPA, S_OFF(line_opa)},
        {SP_ARC_COLOR, SP_ARC_OPA, S_OFF(arc_opa)},
        {SP_IMAGE_RECOLOR, SP_IMAGE_RECOLOR_OPA, S_OFF(image_recolor_opa)},
    };
    for (size_t i = 0; i < sizeof(s_pairs) / sizeof(s_pairs[0]); i++) {
        if (s_pairs[i].color_id == id) {
            *out_opa_id = s_pairs[i].opa_id;
            *out_opa_off = s_pairs[i].opa_offset;
            return true;
        }
    }
    return false;
}

static bool parse_style_value_safe(lua_State *L, int val_idx, const lua_lvgl_style_prop_desc_t *desc,
                                   lua_lvgl_style_spec_t *spec, uint64_t explicit_mask, char *err, size_t err_sz)
{
    void *dst = (uint8_t *)spec + desc->offset;

    switch (desc->kind) {
    case SV_COLOR: {
        lua_lvgl_style_prop_id_t opa_id = SP_BG_OPA;
        size_t opa_off = 0;
        if (color_companion_opa(desc->id, &opa_id, &opa_off)) {
            bool has_alpha = false;
            lv_opa_t alpha = LV_OPA_COVER;
            if (lua_lvgl_parse_color_alpha(L, val_idx, (lv_color_t *)dst, &has_alpha, &alpha) != ESP_OK) {
                snprintf(err, err_sz, "lvgl style '%s' must be a 0xRRGGBB number or '#RRGGBB'/'#RRGGBBAA' string", desc->name);
                return false;
            }
            if (has_alpha && !(explicit_mask & SP_BIT(opa_id))) {
                *(lv_opa_t *)((uint8_t *)spec + opa_off) = alpha;
                spec->mask |= SP_BIT(opa_id);
            }
        } else if (lua_lvgl_parse_color(L, val_idx, (lv_color_t *)dst) != ESP_OK) {
            snprintf(err, err_sz, "lvgl style '%s' must be a 0xRRGGBB number or '#RRGGBB' string", desc->name);
            return false;
        }
        return true;
    }
    case SV_OPA: {
        if (!lua_isinteger(L, val_idx)) {
            snprintf(err, err_sz, "lvgl style '%s' must be an integer in [0, 255]", desc->name);
            return false;
        }
        lua_Integer v = lua_tointeger(L, val_idx);
        if (v < 0 || v > 255) {
            snprintf(err, err_sz, "lvgl style '%s' must be in [0, 255]", desc->name);
            return false;
        }
        *(lv_opa_t *)dst = (lv_opa_t)v;
        return true;
    }
    case SV_INT:
        if (!lua_isinteger(L, val_idx)) {
            snprintf(err, err_sz, "lvgl style '%s' must be an integer", desc->name);
            return false;
        }
        {
            lua_Integer v = lua_tointeger(L, val_idx);
            if (desc->id == SP_TRANSFORM_SCALE && v < 1) {
                snprintf(err, err_sz, "lvgl style 'transform_scale' must be positive");
                return false;
            }
            *(int32_t *)dst = (int32_t)v;
        }
        return true;
    case SV_BOOL:
        if (!lua_isboolean(L, val_idx)) {
            snprintf(err, err_sz, "lvgl style '%s' must be a boolean", desc->name);
            return false;
        }
        *(bool *)dst = lua_toboolean(L, val_idx) != 0;
        return true;
    case SV_DIM:
        return parse_dim_safe(L, val_idx, desc->name, (int32_t *)dst, err, err_sz);
    case SV_SIGNED_DIM:
        return parse_signed_dim_safe(L, val_idx, desc->name, (int32_t *)dst, err, err_sz);
    case SV_GRAD_DIR: {
        static const lua_lvgl_enum_entry_t s_grad_dirs[] = {
            {"none", LV_GRAD_DIR_NONE},
            {"ver", LV_GRAD_DIR_VER},
            {"hor", LV_GRAD_DIR_HOR},
        };
        const char *v = lua_type(L, val_idx) == LUA_TSTRING ? lua_tostring(L, val_idx) : NULL;
        int32_t dir = 0;
        if (!v || lua_lvgl_lookup_enum(s_grad_dirs, sizeof(s_grad_dirs) / sizeof(s_grad_dirs[0]),
                                       v, &dir, false, 0) != ESP_OK) {
            snprintf(err, err_sz, "lvgl style 'bg_grad_dir' must be none, ver, or hor");
            return false;
        }
        *(lv_grad_dir_t *)dst = (lv_grad_dir_t)dir;
        return true;
    }
    case SV_BORDER_SIDE: {
        static const lua_lvgl_enum_entry_t s_sides[] = {
            {"none", LV_BORDER_SIDE_NONE},
            {"bottom", LV_BORDER_SIDE_BOTTOM},
            {"top", LV_BORDER_SIDE_TOP},
            {"left", LV_BORDER_SIDE_LEFT},
            {"right", LV_BORDER_SIDE_RIGHT},
            {"full", LV_BORDER_SIDE_FULL},
            {"internal", LV_BORDER_SIDE_INTERNAL},
        };
        int32_t mask = 0;
        if (!parse_bitmask_enum_safe(L, val_idx, "border_side", s_sides,
                                     sizeof(s_sides) / sizeof(s_sides[0]), &mask, err, err_sz)) {
            return false;
        }
        *(lv_border_side_t *)dst = (lv_border_side_t)mask;
        return true;
    }
    case SV_TEXT_ALIGN: {
        static const lua_lvgl_enum_entry_t s_text_aligns[] = {
            {"auto", LV_TEXT_ALIGN_AUTO},
            {"left", LV_TEXT_ALIGN_LEFT},
            {"center", LV_TEXT_ALIGN_CENTER},
            {"right", LV_TEXT_ALIGN_RIGHT},
        };
        const char *v = lua_type(L, val_idx) == LUA_TSTRING ? lua_tostring(L, val_idx) : NULL;
        int32_t align = 0;
        if (!v || lua_lvgl_lookup_enum(s_text_aligns, sizeof(s_text_aligns) / sizeof(s_text_aligns[0]),
                                       v, &align, false, 0) != ESP_OK) {
            snprintf(err, err_sz, "lvgl style 'text_align' must be auto, left, center, or right");
            return false;
        }
        *(lv_text_align_t *)dst = (lv_text_align_t)align;
        return true;
    }
    case SV_TEXT_DECOR: {
        static const lua_lvgl_enum_entry_t s_decors[] = {
            {"none", LV_TEXT_DECOR_NONE},
            {"underline", LV_TEXT_DECOR_UNDERLINE},
            {"strikethrough", LV_TEXT_DECOR_STRIKETHROUGH},
        };
        int32_t mask = 0;
        if (!parse_bitmask_enum_safe(L, val_idx, "text_decor", s_decors,
                                     sizeof(s_decors) / sizeof(s_decors[0]), &mask, err, err_sz)) {
            return false;
        }
        *(lv_text_decor_t *)dst = (lv_text_decor_t)mask;
        return true;
    }
    case SV_FONT: {
        lua_lvgl_font_ud_t *font_ud = (lua_lvgl_font_ud_t *)luaL_testudata(L, val_idx, LUA_LVGL_FONT_MT);
        if (!font_ud) {
            snprintf(err, err_sz, "lvgl style 'font' must be an lvgl font object");
            return false;
        }
        *(lua_lvgl_font_ud_t **)dst = font_ud;
        return true;
    }
    }
    return false;
}

static void apply_implicit_color_opa_defaults(lua_lvgl_style_spec_t *spec)
{
    static const struct {
        lua_lvgl_style_prop_id_t color_id;
        lua_lvgl_style_prop_id_t opa_id;
        size_t opa_offset;
    } s_cover_defaults[] = {
        {SP_BG_COLOR, SP_BG_OPA, S_OFF(bg_opa)},
        {SP_BORDER_COLOR, SP_BORDER_OPA, S_OFF(border_opa)},
        {SP_SHADOW_COLOR, SP_SHADOW_OPA, S_OFF(shadow_opa)},
        {SP_OUTLINE_COLOR, SP_OUTLINE_OPA, S_OFF(outline_opa)},
        {SP_IMAGE_RECOLOR, SP_IMAGE_RECOLOR_OPA, S_OFF(image_recolor_opa)},
    };
    for (size_t i = 0; i < sizeof(s_cover_defaults) / sizeof(s_cover_defaults[0]); i++) {
        uint64_t cbit = SP_BIT(s_cover_defaults[i].color_id);
        uint64_t obit = SP_BIT(s_cover_defaults[i].opa_id);
        if ((spec->mask & cbit) && !(spec->mask & obit)) {
            *(lv_opa_t *)((uint8_t *)spec + s_cover_defaults[i].opa_offset) = LV_OPA_COVER;
            spec->mask |= obit;
        }
    }
    if ((spec->mask & SP_BIT(SP_BORDER_WIDTH)) && spec->border_width > 0 && !(spec->mask & SP_BIT(SP_BORDER_OPA))) {
        spec->border_opa = LV_OPA_COVER;
        spec->mask |= SP_BIT(SP_BORDER_OPA);
    }
}

static bool parse_transition_safe(lua_State *L, int index, lua_lvgl_transition_spec_t *out, char *err, size_t err_sz)
{
    memset(out, 0, sizeof(*out));
    out->duration = 150;
    bool easing_ok = false;
    out->easing = lua_lvgl_parse_easing(NULL, &easing_ok);

    index = lua_absindex(L, index);
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl style 'transition' must be a table");
        return false;
    }
    size_t prop_count = 0;
    bool has_props = false;
    lua_pushnil(L);
    while (lua_next(L, index)) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            lua_pop(L, 2);
            snprintf(err, err_sz, "lvgl style transition keys must be strings");
            return false;
        }
        const char *k = lua_tostring(L, -2);
        if (strcmp(k, "props") == 0) {
            if (!lua_istable(L, -1) || lua_rawlen(L, -1) == 0) {
                lua_pop(L, 2);
                snprintf(err, err_sz, "lvgl style transition 'props' must be a non-empty array");
                return false;
            }
            size_t n = lua_rawlen(L, -1);
            for (size_t i = 1; i <= n; i++) {
                lua_rawgeti(L, -1, (lua_Integer)i);
                const char *pname = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
                const lua_lvgl_style_prop_desc_t *pdesc = find_style_prop(pname);
                lua_pop(L, 1);
                if (!pdesc) {
                    lua_pop(L, 2);
                    snprintf(err, err_sz, "lvgl style transition contains unknown prop '%s'", pname ? pname : "?");
                    return false;
                }
                if (pdesc->id == SP_PAD) {
                    static const lv_style_prop_t s_pads[] = {
                        LV_STYLE_PAD_LEFT, LV_STYLE_PAD_RIGHT, LV_STYLE_PAD_TOP, LV_STYLE_PAD_BOTTOM
                    };
                    if (prop_count + 4 > LUA_LVGL_MAX_TRANSITION_PROPS) {
                        lua_pop(L, 2);
                        snprintf(err, err_sz, "lvgl style transition supports at most %d props", LUA_LVGL_MAX_TRANSITION_PROPS);
                        return false;
                    }
                    for (size_t p = 0; p < 4; p++) {
                        out->props[prop_count++] = s_pads[p];
                    }
                } else if (pdesc->id == SP_TRANSFORM_SCALE) {
                    if (prop_count + 2 > LUA_LVGL_MAX_TRANSITION_PROPS) {
                        lua_pop(L, 2);
                        snprintf(err, err_sz, "lvgl style transition supports at most %d props", LUA_LVGL_MAX_TRANSITION_PROPS);
                        return false;
                    }
                    out->props[prop_count++] = LV_STYLE_TRANSFORM_SCALE_X;
                    out->props[prop_count++] = LV_STYLE_TRANSFORM_SCALE_Y;
                } else {
                    if (prop_count + 1 > LUA_LVGL_MAX_TRANSITION_PROPS) {
                        lua_pop(L, 2);
                        snprintf(err, err_sz, "lvgl style transition supports at most %d props", LUA_LVGL_MAX_TRANSITION_PROPS);
                        return false;
                    }
                    out->props[prop_count++] = (lv_style_prop_t)pdesc->lv_prop;
                }
            }
            has_props = true;
        } else if (strcmp(k, "duration") == 0) {
            if (!lua_isinteger(L, -1) || lua_tointeger(L, -1) < 0) {
                lua_pop(L, 2);
                snprintf(err, err_sz, "lvgl style transition 'duration' must be a non-negative integer");
                return false;
            }
            out->duration = (uint32_t)lua_tointeger(L, -1);
        } else if (strcmp(k, "delay") == 0) {
            if (!lua_isinteger(L, -1) || lua_tointeger(L, -1) < 0) {
                lua_pop(L, 2);
                snprintf(err, err_sz, "lvgl style transition 'delay' must be a non-negative integer");
                return false;
            }
            out->delay = (uint32_t)lua_tointeger(L, -1);
        } else if (strcmp(k, "easing") == 0) {
            const char *ename = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
            out->easing = lua_lvgl_parse_easing(ename, &easing_ok);
            if (!ename || !easing_ok) {
                lua_pop(L, 2);
                snprintf(err, err_sz, "lvgl style transition 'easing' is invalid");
                return false;
            }
        } else {
            snprintf(err, err_sz, "lvgl style transition has unknown option '%s'", k);
            lua_pop(L, 2);
            return false;
        }
        lua_pop(L, 1);
    }
    if (!has_props || prop_count == 0) {
        snprintf(err, err_sz, "lvgl style transition requires 'props'");
        return false;
    }
    out->props[prop_count] = 0;
    out->present = true;
    return true;
}

static bool parse_style_spec_ext_safe(lua_State *L, int index, lua_lvgl_style_spec_t *out,
                                      lua_lvgl_transition_spec_t *out_trans, char *err, size_t err_sz)
{
    uint64_t explicit_mask = 0;

    memset(out, 0, sizeof(*out));
    if (out_trans) {
        memset(out_trans, 0, sizeof(*out_trans));
    }
    index = lua_absindex(L, index);
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl style options must be a table");
        return false;
    }
    lua_pushnil(L);
    while (lua_next(L, index)) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            lua_pop(L, 2);
            snprintf(err, err_sz, "lvgl style has non-string key");
            return false;
        }
        const char *key = lua_tostring(L, -2);
        if (strcmp(key, "transition") == 0) {
            if (!out_trans) {
                lua_pop(L, 2);
                snprintf(err, err_sz, "lvgl style 'transition' is only supported on lvgl.style objects");
                return false;
            }
            if (!parse_transition_safe(L, lua_gettop(L), out_trans, err, err_sz)) {
                lua_pop(L, 2);
                return false;
            }
            lua_pop(L, 1);
            continue;
        }
        const lua_lvgl_style_prop_desc_t *desc = find_style_prop(key);
        if (!desc) {
            lv_style_selector_t sel;
            lua_pop(L, 2);
            if (lua_lvgl_parse_selector(key, false, &sel) == ESP_OK) {
                snprintf(err, err_sz, "lvgl style table cannot mix style properties and selector keys");
            } else {
                snprintf(err, err_sz, "lvgl style has unknown option or selector '%s'", key);
            }
            return false;
        }
        explicit_mask |= SP_BIT(desc->id);
        if (!parse_style_value_safe(L, lua_gettop(L), desc, out, explicit_mask, err, err_sz)) {
            lua_pop(L, 2);
            return false;
        }
        out->mask |= SP_BIT(desc->id);
        lua_pop(L, 1);
    }
    apply_implicit_color_opa_defaults(out);
    return true;
}

static bool parse_style_spec_safe(lua_State *L, int index, lua_lvgl_style_spec_t *out, char *err, size_t err_sz)
{
    return parse_style_spec_ext_safe(L, index, out, NULL, err, err_sz);
}

void lua_lvgl_parse_style_spec(lua_State *L, int index, lua_lvgl_style_spec_t *out)
{
    char err[160] = {0};

    if (!parse_style_spec_safe(L, index, out, err, sizeof(err))) {
        luaL_error(L, "%s", err);
    }
}

static bool push_style_entry(lua_lvgl_style_list_t *list, const lua_lvgl_style_entry_t *entry, char *err, size_t err_sz)
{
    if (list->count == list->cap) {
        size_t next_cap = list->cap ? list->cap * 2 : 4;
        lua_lvgl_style_entry_t *grown = realloc(list->entries, next_cap * sizeof(*grown));
        if (!grown) {
            snprintf(err, err_sz, "lvgl style list allocation failed");
            return false;
        }
        list->entries = grown;
        list->cap = next_cap;
    }
    list->entries[list->count++] = *entry;
    return true;
}

static bool check_array_no_mixed_keys(lua_State *L, int index, size_t len, char *err, size_t err_sz)
{
    lua_pushnil(L);
    while (lua_next(L, index)) {
        lua_pop(L, 1);
        if (!lua_isinteger(L, -1)) {
            lua_pop(L, 1);
            snprintf(err, err_sz, "lvgl style array cannot mix string keys");
            return false;
        }
        lua_Integer k = lua_tointeger(L, -1);
        if (k < 1 || (size_t)k > len) {
            lua_pop(L, 1);
            snprintf(err, err_sz, "lvgl style array must have contiguous 1-based keys");
            return false;
        }
    }
    return true;
}

static bool parse_style_target_safe(lua_State *L, int val_idx, lv_style_selector_t selector,
                                    lua_lvgl_style_list_t *list, char *err, size_t err_sz)
{
    lua_lvgl_style_ud_t *shared = (lua_lvgl_style_ud_t *)luaL_testudata(L, val_idx, LUA_LVGL_STYLE_MT);

    if (shared) {
        lua_lvgl_style_entry_t e = {.selector = selector, .shared_style = shared};
        return push_style_entry(list, &e, err, err_sz);
    }
    if (!lua_istable(L, val_idx)) {
        snprintf(err, err_sz, "lvgl style entry must be a table or lvgl.style object");
        return false;
    }
    size_t len = lua_rawlen(L, val_idx);
    if (len > 0) {
        if (!check_array_no_mixed_keys(L, lua_absindex(L, val_idx), len, err, err_sz)) {
            return false;
        }
        for (size_t i = 1; i <= len; i++) {
            lua_rawgeti(L, val_idx, (lua_Integer)i);
            lua_lvgl_style_ud_t *item = (lua_lvgl_style_ud_t *)luaL_testudata(L, -1, LUA_LVGL_STYLE_MT);
            if (item) {
                lua_pop(L, 1);
                lua_lvgl_style_entry_t e = {.selector = selector, .shared_style = item};
                if (!push_style_entry(list, &e, err, err_sz)) {
                    return false;
                }
            } else if (lua_istable(L, -1)) {
                lua_lvgl_style_entry_t e = {.selector = selector, .has_spec = true};
                bool ok = parse_style_spec_safe(L, lua_gettop(L), &e.spec, err, err_sz);
                lua_pop(L, 1);
                if (!ok) {
                    return false;
                }
                if (e.spec.mask != 0 && !push_style_entry(list, &e, err, err_sz)) {
                    return false;
                }
            } else {
                lua_pop(L, 1);
                snprintf(err, err_sz, "lvgl style array elements must be tables or lvgl.style objects");
                return false;
            }
        }
        return true;
    }

    lua_lvgl_style_entry_t e = {.selector = selector, .has_spec = true};
    if (!parse_style_spec_safe(L, val_idx, &e.spec, err, err_sz)) {
        return false;
    }
    if (e.spec.mask == 0) {
        return true;
    }
    return push_style_entry(list, &e, err, err_sz);
}

static bool classify_style_table(lua_State *L, int index, bool *out_is_selector_map, char *err, size_t err_sz)
{
    bool has_prop_keys = false;
    bool has_selector_keys = false;

    lua_pushnil(L);
    while (lua_next(L, index)) {
        lua_pop(L, 1);
        if (lua_type(L, -1) != LUA_TSTRING) {
            lua_pop(L, 1);
            snprintf(err, err_sz, "lvgl style table keys must be strings");
            return false;
        }
        const char *key = lua_tostring(L, -1);
        lv_style_selector_t sel;
        if (strcmp(key, "transition") == 0) {
            snprintf(err, err_sz, "lvgl style 'transition' is only supported on lvgl.style objects");
            lua_pop(L, 1);
            return false;
        }
        if (lua_lvgl_is_style_field_name(key)) {
            has_prop_keys = true;
        } else if (lua_lvgl_parse_selector(key, false, &sel) == ESP_OK) {
            has_selector_keys = true;
        } else {
            snprintf(err, err_sz, "lvgl style has unknown option or selector '%s'", key);
            lua_pop(L, 1);
            return false;
        }
    }
    if (has_prop_keys && has_selector_keys) {
        snprintf(err, err_sz, "lvgl style table cannot mix style properties and selector keys");
        return false;
    }
    *out_is_selector_map = has_selector_keys;
    return true;
}

bool lua_lvgl_parse_style_list_safe(lua_State *L, int index, lua_lvgl_style_list_t *out, char *err, size_t err_sz)
{
    memset(out, 0, sizeof(*out));
    index = lua_absindex(L, index);
    lua_lvgl_style_ud_t *shared = (lua_lvgl_style_ud_t *)luaL_testudata(L, index, LUA_LVGL_STYLE_MT);
    if (shared) {
        lua_lvgl_style_entry_t e = {.selector = LV_PART_MAIN | LV_STATE_DEFAULT, .shared_style = shared};
        if (!push_style_entry(out, &e, err, err_sz)) {
            lua_lvgl_free_style_list(out);
            return false;
        }
        return true;
    }
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl style option must be a table or lvgl.style object");
        return false;
    }

    size_t arr_len = lua_rawlen(L, index);
    if (arr_len > 0) {
        if (!check_array_no_mixed_keys(L, index, arr_len, err, err_sz) ||
                !parse_style_target_safe(L, index, LV_PART_MAIN | LV_STATE_DEFAULT, out, err, err_sz)) {
            lua_lvgl_free_style_list(out);
            return false;
        }
        return true;
    }

    bool has_selector_keys = false;
    if (!classify_style_table(L, index, &has_selector_keys, err, err_sz)) {
        lua_lvgl_free_style_list(out);
        return false;
    }
    if (!has_selector_keys) {
        if (!parse_style_target_safe(L, index, LV_PART_MAIN | LV_STATE_DEFAULT, out, err, err_sz)) {
            lua_lvgl_free_style_list(out);
            return false;
        }
        return true;
    }

    lua_pushnil(L);
    while (lua_next(L, index)) {
        const char *key = lua_tostring(L, -2);
        lv_style_selector_t sel = 0;
        (void)lua_lvgl_parse_selector(key, false, &sel);
        if (!parse_style_target_safe(L, lua_gettop(L), sel, out, err, err_sz)) {
            lua_pop(L, 2);
            lua_lvgl_free_style_list(out);
            return false;
        }
        lua_pop(L, 1);
    }
    return true;
}

void lua_lvgl_free_style_list(lua_lvgl_style_list_t *list)
{
    if (!list) {
        return;
    }
    free(list->entries);
    list->entries = NULL;
    list->count = 0;
    list->cap = 0;
}

static bool resolve_font_locked(lua_lvgl_state_t *lv, const lua_lvgl_style_spec_t *spec, lv_font_t **out_font, const char **out_error)
{
    *out_font = NULL;
    if (!(spec->mask & SP_BIT(SP_FONT))) {
        return true;
    }
    *out_font = lua_lvgl_validate_font_locked(lv, spec->font_ud, out_error);
    return *out_font != NULL;
}

static void write_style_prop(lv_obj_t *obj, lv_style_t *style, lv_style_selector_t selector,
                             lv_style_prop_t prop, lv_style_value_t value)
{
    if (obj) {
        lv_obj_set_local_style_prop(obj, prop, value, selector);
    } else {
        lv_style_set_prop(style, prop, value);
    }
}

static bool apply_style_spec_common_locked(lua_lvgl_state_t *lv, lv_obj_t *obj, lv_style_t *style,
                                           lv_style_selector_t selector, const lua_lvgl_style_spec_t *spec,
                                           const char **out_error)
{
    lv_font_t *font = NULL;

    if (!resolve_font_locked(lv, spec, &font, out_error)) {
        return false;
    }
    uint64_t m = spec->mask;
    for (size_t i = 0; i < sizeof(s_style_props) / sizeof(s_style_props[0]); i++) {
        const lua_lvgl_style_prop_desc_t *desc = &s_style_props[i];
        if (!(m & SP_BIT(desc->id))) {
            continue;
        }
        const uint8_t *src = (const uint8_t *)spec + desc->offset;
        lv_style_value_t v = {.num = 0};
        switch ((lua_lvgl_style_val_kind_t)desc->kind) {
        case SV_COLOR:      v.color = *(const lv_color_t *)src; break;
        case SV_OPA:        v.num = *(const lv_opa_t *)src; break;
        case SV_INT:
        case SV_DIM:
        case SV_SIGNED_DIM: v.num = *(const int32_t *)src; break;
        case SV_BOOL:       v.num = *(const bool *)src ? 1 : 0; break;
        case SV_GRAD_DIR:   v.num = (int32_t) * (const lv_grad_dir_t *)src; break;
        case SV_BORDER_SIDE: v.num = (int32_t) * (const lv_border_side_t *)src; break;
        case SV_TEXT_ALIGN: v.num = (int32_t) * (const lv_text_align_t *)src; break;
        case SV_TEXT_DECOR: v.num = (int32_t) * (const lv_text_decor_t *)src; break;
        case SV_FONT:       v.ptr = font; break;
        }
        if (desc->id == SP_PAD) {
            write_style_prop(obj, style, selector, LV_STYLE_PAD_LEFT, v);
            write_style_prop(obj, style, selector, LV_STYLE_PAD_RIGHT, v);
            write_style_prop(obj, style, selector, LV_STYLE_PAD_TOP, v);
            write_style_prop(obj, style, selector, LV_STYLE_PAD_BOTTOM, v);
        } else if (desc->id == SP_TRANSFORM_SCALE) {
            write_style_prop(obj, style, selector, LV_STYLE_TRANSFORM_SCALE_X, v);
            write_style_prop(obj, style, selector, LV_STYLE_TRANSFORM_SCALE_Y, v);
        } else {
            write_style_prop(obj, style, selector, (lv_style_prop_t)desc->lv_prop, v);
        }
    }
    return true;
}

bool lua_lvgl_apply_style_spec_to_obj_locked(lua_lvgl_state_t *lv, lv_obj_t *obj, const lua_lvgl_style_spec_t *spec,
                                             lv_style_selector_t selector, const char **out_error)
{
    return apply_style_spec_common_locked(lv, obj, NULL, selector, spec, out_error);
}

bool lua_lvgl_apply_style_spec_to_style_locked(lua_lvgl_state_t *lv, lv_style_t *style, const lua_lvgl_style_spec_t *spec,
                                               const char **out_error)
{
    return apply_style_spec_common_locked(lv, NULL, style, 0, spec, out_error);
}

static lua_lvgl_style_record_t *validate_style_locked(lua_lvgl_state_t *lv, const lua_lvgl_style_ud_t *ud, const char **out_error)
{
    lua_lvgl_style_record_t *rec = ud ? ud->record : NULL;

    if (!lv->runtime_initialized) {
        *out_error = "lvgl runtime is not initialized";
        return NULL;
    }
    if (!rec || !rec->valid || rec->generation != lv->generation) {
        *out_error = "lvgl style is invalid or belongs to an old runtime";
        return NULL;
    }
    return rec;
}

bool lua_lvgl_apply_style_list_locked(lua_lvgl_state_t *lv, lv_obj_t *obj, const lua_lvgl_style_list_t *list, const char **out_error)
{
    if (!list || list->count == 0) {
        return true;
    }
    for (size_t i = 0; i < list->count; i++) {
        const lua_lvgl_style_entry_t *e = &list->entries[i];
        if (e->shared_style) {
            lua_lvgl_style_record_t *rec = validate_style_locked(lv, e->shared_style, out_error);
            if (!rec) {
                return false;
            }
            lv_obj_add_style(obj, &rec->style, e->selector);
        } else if (e->has_spec) {
            if (!lua_lvgl_apply_style_spec_to_obj_locked(lv, obj, &e->spec, e->selector, out_error)) {
                return false;
            }
        }
    }
    return true;
}

void lua_lvgl_release_styles_locked(lua_lvgl_state_t *lv)
{
    lua_lvgl_style_record_t **cursor = &lv->styles;

    while (*cursor) {
        lua_lvgl_style_record_t *rec = *cursor;
        if (rec->generation == lv->generation) {
            *cursor = rec->next;
            if (rec->valid) {
                lv_style_reset(&rec->style);
                rec->valid = false;
            }
            free(rec);
        } else {
            cursor = &rec->next;
        }
    }
}

static void apply_transition_to_record_locked(lua_lvgl_style_record_t *rec, const lua_lvgl_transition_spec_t *trans)
{
    if (!trans || !trans->present) {
        return;
    }
    memcpy(rec->transition_props, trans->props, sizeof(rec->transition_props));
    lv_style_transition_dsc_init(&rec->transition, rec->transition_props,
                                 trans->easing, trans->duration, trans->delay, NULL);
    lv_style_set_transition(&rec->style, &rec->transition);
    rec->has_transition = true;
}

static int lua_lvgl_style_create(lua_State *L)
{
    bool has_props = !lua_isnoneornil(L, 1);
    lua_lvgl_style_spec_t spec = {0};
    lua_lvgl_transition_spec_t trans = {0};

    if (has_props) {
        char parse_err[160] = {0};
        if (!parse_style_spec_ext_safe(L, 1, &spec, &trans, parse_err, sizeof(parse_err))) {
            return luaL_error(L, "%s", parse_err);
        }
    }

    /* Pre-allocate userdata outside the LVGL lock. */
    lua_lvgl_style_ud_t *ud = (lua_lvgl_style_ud_t *)lua_newuserdata(L, sizeof(*ud));
    ud->record = NULL;
    luaL_getmetatable(L, LUA_LVGL_STYLE_MT);
    lua_setmetatable(L, -2);

    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_state_lock(lv);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!lv->runtime_initialized) {
        lua_lvgl_state_unlock(lv);
        return luaL_error(L, "lvgl runtime is not initialized");
    }

    lua_lvgl_style_record_t *rec = (lua_lvgl_style_record_t *)calloc(1, sizeof(*rec));
    if (!rec) {
        lua_lvgl_state_unlock(lv);
        return luaL_error(L, "lvgl style allocation failed");
    }
    lv_style_init(&rec->style);
    rec->state = lv;
    rec->generation = lv->generation;
    rec->valid = true;

    if (has_props) {
        const char *style_err = NULL;
        if (!lua_lvgl_apply_style_spec_to_style_locked(lv, &rec->style, &spec, &style_err)) {
            lv_style_reset(&rec->style);
            free(rec);
            rec = NULL;
            lua_lvgl_state_unlock(lv);
            return luaL_error(L, "%s", style_err);
        }
        apply_transition_to_record_locked(rec, &trans);
    }
    rec->next = lv->styles;
    lv->styles = rec;
    ud->record = rec;
    lua_lvgl_state_unlock(lv);
    return 1;
}

static int lua_lvgl_style_set(lua_State *L)
{
    lua_lvgl_style_ud_t *ud = (lua_lvgl_style_ud_t *)luaL_checkudata(L, 1, LUA_LVGL_STYLE_MT);
    lua_lvgl_style_spec_t spec;
    lua_lvgl_transition_spec_t trans = {0};
    char parse_err[160] = {0};
    const char *style_err = NULL;
    lua_lvgl_state_t *lv = lua_lvgl_state(L);

    if (!parse_style_spec_ext_safe(L, 2, &spec, &trans, parse_err, sizeof(parse_err))) {
        return luaL_error(L, "%s", parse_err);
    }
    esp_err_t err = lua_lvgl_state_lock(lv);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_style_record_t *rec = validate_style_locked(lv, ud, &style_err);
    if (!rec || !lua_lvgl_apply_style_spec_to_style_locked(lv, &rec->style, &spec, &style_err)) {
        lua_lvgl_state_unlock(lv);
        return luaL_error(L, "%s", style_err);
    }
    apply_transition_to_record_locked(rec, &trans);
    lv_obj_report_style_change(&rec->style);
    lua_lvgl_state_unlock(lv);
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_lvgl_style_reset(lua_State *L)
{
    lua_lvgl_style_ud_t *ud = (lua_lvgl_style_ud_t *)luaL_checkudata(L, 1, LUA_LVGL_STYLE_MT);
    const char *style_err = NULL;
    lua_lvgl_state_t *lv = lua_lvgl_state(L);

    esp_err_t err = lua_lvgl_state_lock(lv);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_style_record_t *rec = validate_style_locked(lv, ud, &style_err);
    if (!rec) {
        lua_lvgl_state_unlock(lv);
        return luaL_error(L, "%s", style_err);
    }
    lv_style_reset(&rec->style);
    rec->has_transition = false;
    lv_obj_report_style_change(&rec->style);
    lua_lvgl_state_unlock(lv);
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_lvgl_style_is_valid(lua_State *L)
{
    lua_lvgl_style_ud_t *ud = (lua_lvgl_style_ud_t *)luaL_checkudata(L, 1, LUA_LVGL_STYLE_MT);
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    bool valid = false;

    if (lua_lvgl_state_lock(lv) == ESP_OK) {
        const char *err = NULL;
        valid = validate_style_locked(lv, ud, &err) != NULL;
        lua_lvgl_state_unlock(lv);
    }
    lua_pushboolean(L, valid);
    return 1;
}

static int lua_lvgl_style_gc(lua_State *L)
{
    lua_lvgl_style_ud_t *ud = (lua_lvgl_style_ud_t *)lua_touserdata(L, 1);

    if (ud) {
        /* Style records live until runtime teardown so bound widgets never read freed lv_style_t memory. */
        ud->record = NULL;
    }
    return 0;
}

void lua_lvgl_register_style_metatable(lua_State *L)
{
    for (size_t i = 1; i < sizeof(s_style_props) / sizeof(s_style_props[0]); i++) {
        assert(strcmp(s_style_props[i - 1].name, s_style_props[i].name) < 0);
    }

    static const luaL_Reg style_methods[] = {
        {"set", lua_lvgl_style_set},
        {"reset", lua_lvgl_style_reset},
        {"is_valid", lua_lvgl_style_is_valid},
        {NULL, NULL},
    };

    if (luaL_newmetatable(L, LUA_LVGL_STYLE_MT)) {
        lua_newtable(L);
        luaL_setfuncs(L, style_methods, 0);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lua_lvgl_style_gc);
        lua_setfield(L, -2, "__gc");
        lua_pushstring(L, LUA_LVGL_STYLE_MT);
        lua_setfield(L, -2, "__name");
    }
    lua_pop(L, 1);
}

int lua_lvgl_set_style(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_style_selector_t selector = LV_PART_MAIN | LV_STATE_DEFAULT;
    lua_lvgl_style_spec_t single_spec;
    bool use_single = false;
    lua_lvgl_style_list_t list = {0};
    const char *style_err = NULL;
    char err[160] = {0};
    lv_obj_t *obj;

    if (luaL_testudata(L, 2, LUA_LVGL_STYLE_MT)) {
        return luaL_error(L, "lvgl set_style takes inline property tables; use add_style for lvgl.style objects");
    }
    if (!lua_istable(L, 2)) {
        return luaL_error(L, "lvgl style options must be a table");
    }

    if (!lua_isnoneornil(L, 3)) {
        const char *sel_str = luaL_checkstring(L, 3);
        if (lua_lvgl_parse_selector(sel_str, false, &selector) != ESP_OK) {
            return luaL_error(L, "lvgl invalid style selector '%s'", sel_str);
        }
        lua_lvgl_parse_style_spec(L, 2, &single_spec);
        use_single = true;
    } else if (lua_rawlen(L, 2) > 0) {
        return luaL_error(L, "lvgl set_style does not accept arrays; use add_style for lvgl.style objects");
    } else {
        /* Peek the first key so plain property tables use a zero-malloc single pass on the stack. */
        lua_pushnil(L);
        if (lua_next(L, 2) == 0) {
            single_spec.mask = 0;
            use_single = true;
        } else {
            bool first_is_prop = (lua_type(L, -2) == LUA_TSTRING) &&
                                 lua_lvgl_is_style_field_name(lua_tostring(L, -2));
            lua_pop(L, 2);
            if (first_is_prop) {
                lua_lvgl_parse_style_spec(L, 2, &single_spec);
                use_single = true;
            } else {
                bool is_selector_map = false;
                if (!classify_style_table(L, 2, &is_selector_map, err, sizeof(err))) {
                    return luaL_error(L, "%s", err);
                }
                if (!is_selector_map) {
                    lua_lvgl_parse_style_spec(L, 2, &single_spec);
                    use_single = true;
                } else {
                    lua_pushnil(L);
                    while (lua_next(L, 2)) {
                        const char *key = lua_tostring(L, -2);
                        lua_lvgl_style_entry_t e = {.has_spec = true};
                        (void)lua_lvgl_parse_selector(key, false, &e.selector);
                        if (!parse_style_spec_safe(L, lua_gettop(L), &e.spec, err, sizeof(err)) ||
                                (e.spec.mask != 0 && !push_style_entry(&list, &e, err, sizeof(err)))) {
                            lua_pop(L, 2);
                            lua_lvgl_free_style_list(&list);
                            return luaL_error(L, "%s", err);
                        }
                        lua_pop(L, 1);
                    }
                }
            }
        }
    }

    esp_err_t lock_err = lua_lvgl_lock(L);
    if (lock_err != ESP_OK) {
        lua_lvgl_free_style_list(&list);
        return lua_lvgl_error_esp(L, "lock", lock_err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, NULL, &style_err);
    if (!obj) {
        lua_lvgl_unlock(L);
        lua_lvgl_free_style_list(&list);
        return luaL_error(L, "%s", style_err);
    }
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    bool applied = use_single
                   ? (single_spec.mask == 0 ||
                      lua_lvgl_apply_style_spec_to_obj_locked(lv, obj, &single_spec, selector, &style_err))
                   : lua_lvgl_apply_style_list_locked(lv, obj, &list, &style_err);
    lua_lvgl_unlock(L);
    lua_lvgl_free_style_list(&list);
    if (!applied) {
        return luaL_error(L, "%s", style_err);
    }
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_add_style(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_style_ud_t *style_ud = (lua_lvgl_style_ud_t *)luaL_checkudata(L, 2, LUA_LVGL_STYLE_MT);
    lv_style_selector_t selector = LV_PART_MAIN | LV_STATE_DEFAULT;
    const char *style_err = NULL;
    lv_obj_t *obj;

    if (!lua_isnoneornil(L, 3)) {
        const char *sel_str = luaL_checkstring(L, 3);
        if (lua_lvgl_parse_selector(sel_str, false, &selector) != ESP_OK) {
            return luaL_error(L, "lvgl invalid style selector '%s'", sel_str);
        }
    }
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lua_lvgl_style_record_t *rec = validate_style_locked(lua_lvgl_state(L), style_ud, &style_err);
    if (!rec) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", style_err);
    }
    lv_obj_add_style(obj, &rec->style, selector);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_remove_style(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_style_ud_t *style_ud = NULL;
    lv_style_selector_t selector = LV_PART_MAIN | LV_STATE_DEFAULT;
    const char *style_err = NULL;
    lv_obj_t *obj;
    int top = lua_gettop(L);

    if (top >= 2 && !lua_isnoneornil(L, 2)) {
        if (lua_type(L, 2) == LUA_TSTRING) {
            const char *sel_str = lua_tostring(L, 2);
            if (top >= 3 && !lua_isnoneornil(L, 3)) {
                return luaL_argerror(L, 3, "unexpected argument when selector is already provided");
            }
            if (lua_lvgl_parse_selector(sel_str, true, &selector) != ESP_OK) {
                return luaL_error(L, "lvgl invalid style selector '%s'", sel_str);
            }
        } else {
            style_ud = (lua_lvgl_style_ud_t *)luaL_checkudata(L, 2, LUA_LVGL_STYLE_MT);
            selector = (lv_style_selector_t)LV_PART_ANY | (lv_style_selector_t)LV_STATE_ANY;
        }
    }
    if (!style_ud && top >= 3 && !lua_isnoneornil(L, 3)) {
        return luaL_argerror(L, 3, "unexpected argument");
    }
    if (style_ud && top >= 3 && !lua_isnoneornil(L, 3)) {
        if (lua_type(L, 3) != LUA_TSTRING) {
            return luaL_argerror(L, 3, "selector must be a string");
        }
        const char *sel_str = lua_tostring(L, 3);
        if (lua_lvgl_parse_selector(sel_str, true, &selector) != ESP_OK) {
            return luaL_error(L, "lvgl invalid style selector '%s'", sel_str);
        }
    }

    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lv_style_t *style_ptr = NULL;
    if (style_ud) {
        lua_lvgl_style_record_t *rec = validate_style_locked(lua_lvgl_state(L), style_ud, &style_err);
        if (!rec) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "%s", style_err);
        }
        style_ptr = &rec->style;
    }
    lv_obj_remove_style(obj, style_ptr, selector);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_remove_style_all(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_ANY, lv_obj_remove_style_all);
}

const luaL_Reg lua_lvgl_style_module_funcs[] = {
    {"style", lua_lvgl_style_create},
    {NULL, NULL},
};
