/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

typedef struct {
    lua_lvgl_obj_record_t *chart_record;
    lv_chart_series_t *series;
    uint32_t generation;
} lua_lvgl_chart_series_ud_t;

typedef struct {
    lua_lvgl_obj_record_t *group_record;
    lv_span_t *span;
    uint32_t generation;
    bool valid;
} lua_lvgl_span_ud_t;

typedef struct {
    void *buf;
    size_t size;
    int width;
    int height;
} lua_lvgl_canvas_ext_t;

typedef struct {
    lv_calendar_date_t *dates;
    size_t date_count;
    char **day_names;
    size_t day_name_count;
} lua_lvgl_calendar_ext_t;

typedef struct {
    char **items;
    size_t count;
} lua_lvgl_str_array_ext_t;

static void canvas_ext_free(void *ext)
{
    lua_lvgl_canvas_ext_t *c = (lua_lvgl_canvas_ext_t *)ext;
    if (!c) {
        return;
    }
    free(c->buf);
    c->buf = NULL;
    free(c);
}

static void calendar_ext_free(void *ext)
{
    lua_lvgl_calendar_ext_t *cal = (lua_lvgl_calendar_ext_t *)ext;
    if (!cal) {
        return;
    }
    free(cal->dates);
    if (cal->day_names) {
        for (size_t i = 0; i < cal->day_name_count; i++) {
            free(cal->day_names[i]);
        }
        free(cal->day_names);
    }
    free(cal);
}

static void str_array_ext_free(void *ext)
{
    lua_lvgl_str_array_ext_t *arr = (lua_lvgl_str_array_ext_t *)ext;
    if (!arr) {
        return;
    }
    if (arr->items) {
        for (size_t i = 0; i < arr->count; i++) {
            free(arr->items[i]);
        }
        free(arr->items);
    }
    free(arr);
}

static bool build_null_term_strings_safe(lua_State *L, int index, char ***out_arr, size_t *out_count,
                                         char *err, size_t err_sz)
{
    *out_arr = NULL;
    *out_count = 0;
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl string array must be a table");
        return false;
    }
    size_t count = lua_rawlen(L, index);
    char **arr = (char **)calloc(count + 1, sizeof(char *));
    if (!arr) {
        snprintf(err, err_sz, "lvgl string array allocation failed");
        return false;
    }
    for (size_t i = 1; i <= count; i++) {
        lua_rawgeti(L, index, (lua_Integer)i);
        if (lua_type(L, -1) != LUA_TSTRING) {
            lua_pop(L, 1);
            for (size_t j = 0; j < i - 1; j++) {
                free(arr[j]);
            }
            free(arr);
            snprintf(err, err_sz, "lvgl string array elements must be strings");
            return false;
        }
        const char *text = lua_tostring(L, -1);
        size_t len = strlen(text);
        arr[i - 1] = (char *)malloc(len + 1);
        if (!arr[i - 1]) {
            lua_pop(L, 1);
            for (size_t j = 0; j < i - 1; j++) {
                free(arr[j]);
            }
            free(arr);
            snprintf(err, err_sz, "lvgl string allocation failed");
            return false;
        }
        memcpy(arr[i - 1], text, len + 1);
        lua_pop(L, 1);
    }
    arr[count] = NULL;
    *out_arr = arr;
    *out_count = count;
    return true;
}

static bool date_from_table_safe(lua_State *L, int index, lv_calendar_date_t *out, char *err, size_t err_sz)
{
    index = lua_absindex(L, index);
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl date must be {year, month, day}");
        return false;
    }
    lua_rawgeti(L, index, 1);
    bool y_ok = lua_isinteger(L, -1) != 0;
    lua_Integer y = y_ok ? lua_tointeger(L, -1) : 0;
    lua_pop(L, 1);

    lua_rawgeti(L, index, 2);
    bool m_ok = lua_isinteger(L, -1) != 0;
    lua_Integer m = m_ok ? lua_tointeger(L, -1) : 0;
    lua_pop(L, 1);

    lua_rawgeti(L, index, 3);
    bool d_ok = lua_isinteger(L, -1) != 0;
    lua_Integer d = d_ok ? lua_tointeger(L, -1) : 0;
    lua_pop(L, 1);

    if (!y_ok || !m_ok || !d_ok || y < 1 || y > 9999 || m < 1 || m > 12 || d < 1 || d > 31) {
        snprintf(err, err_sz, "lvgl invalid calendar date");
        return false;
    }
    out->year = (uint16_t)y;
    out->month = (uint8_t)m;
    out->day = (uint8_t)d;
    return true;
}

static bool build_dates_safe(lua_State *L, int index, lv_calendar_date_t **out_dates, size_t *out_count,
                             char *err, size_t err_sz)
{
    index = lua_absindex(L, index);
    *out_dates = NULL;
    *out_count = 0;
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl highlighted dates must be a table");
        return false;
    }
    size_t count = lua_rawlen(L, index);
    lv_calendar_date_t *dates = (lv_calendar_date_t *)calloc(count ? count : 1, sizeof(*dates));
    if (!dates) {
        snprintf(err, err_sz, "lvgl date allocation failed");
        return false;
    }
    for (size_t i = 1; i <= count; i++) {
        lua_rawgeti(L, index, (lua_Integer)i);
        if (!date_from_table_safe(L, -1, &dates[i - 1], err, err_sz)) {
            lua_pop(L, 1);
            free(dates);
            return false;
        }
        lua_pop(L, 1);
    }
    *out_dates = dates;
    *out_count = count;
    return true;
}

static esp_err_t parse_chart_type(const char *value, lv_chart_type_t *out)
{
    static const lua_lvgl_enum_entry_t s_types[] = {
        {"line", LV_CHART_TYPE_LINE},
        {"none", LV_CHART_TYPE_NONE},
        {"curve", LV_CHART_TYPE_CURVE},
        {"bar", LV_CHART_TYPE_BAR},
        {"stacked", LV_CHART_TYPE_STACKED},
        {"scatter", LV_CHART_TYPE_SCATTER},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_types, value, out, true, LV_CHART_TYPE_LINE);
    return err;
}

static esp_err_t parse_chart_update_mode(const char *value, lv_chart_update_mode_t *out)
{
    static const lua_lvgl_enum_entry_t s_modes[] = {
        {"shift", LV_CHART_UPDATE_MODE_SHIFT},
        {"circular", LV_CHART_UPDATE_MODE_CIRCULAR},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_modes, value, out, true, LV_CHART_UPDATE_MODE_SHIFT);
    return err;
}

static esp_err_t parse_chart_axis(const char *value, lv_chart_axis_t *out)
{
    static const lua_lvgl_enum_entry_t s_axes[] = {
        {"primary_y", LV_CHART_AXIS_PRIMARY_Y},
        {"y", LV_CHART_AXIS_PRIMARY_Y},
        {"secondary_y", LV_CHART_AXIS_SECONDARY_Y},
        {"primary_x", LV_CHART_AXIS_PRIMARY_X},
        {"x", LV_CHART_AXIS_PRIMARY_X},
        {"secondary_x", LV_CHART_AXIS_SECONDARY_X},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_axes, value, out, true, LV_CHART_AXIS_PRIMARY_Y);
    return err;
}

static esp_err_t parse_canvas_cf(const char *value, lv_color_format_t *out)
{
    static const lua_lvgl_enum_entry_t s_cfs[] = {
        {"rgb565", LV_COLOR_FORMAT_RGB565},
        {"rgb888", LV_COLOR_FORMAT_RGB888},
        {"xrgb8888", LV_COLOR_FORMAT_XRGB8888},
        {"argb8888", LV_COLOR_FORMAT_ARGB8888},
        {"native", LV_COLOR_FORMAT_NATIVE},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_cfs, value, out, true, LV_COLOR_FORMAT_RGB565);
    return err;
}

static esp_err_t parse_span_mode(const char *value, lv_span_mode_t *out)
{
    static const lua_lvgl_enum_entry_t s_modes[] = {
        {"fixed", LV_SPAN_MODE_FIXED},
        {"expand", LV_SPAN_MODE_EXPAND},
        {"break", LV_SPAN_MODE_BREAK},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_modes, value, out, true, LV_SPAN_MODE_FIXED);
    return err;
}

static esp_err_t parse_span_overflow(const char *value, lv_span_overflow_t *out)
{
    static const lua_lvgl_enum_entry_t s_overflows[] = {
        {"clip", LV_SPAN_OVERFLOW_CLIP},
        {"ellipsis", LV_SPAN_OVERFLOW_ELLIPSIS},
    };
    esp_err_t err;
    LUA_LVGL_ENUM_ASSIGN(err, s_overflows, value, out, true, LV_SPAN_OVERFLOW_CLIP);
    return err;
}

/* --- List --- */
static int lua_lvgl_list(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {NULL};

    lua_lvgl_parse_common_opts(L, 2, "list", fields, &common);
    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_list_create, "list", &common, NULL, NULL);
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_LIST, &common, NULL, NULL);
}

int lua_lvgl_list_add_text(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    lv_obj_t *list = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_LIST);
    lv_obj_t *obj = lv_list_add_text(list, text);

    if (!obj || !lua_lvgl_push_obj(L, obj, LUA_LVGL_OBJ_LIST_TEXT)) {
        if (obj) {
            lv_obj_delete(obj);
        }
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_list_add_button(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    const char *symbol = lua_isnoneornil(L, 3) ? NULL : luaL_checkstring(L, 3);
    lv_obj_t *list = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_LIST);
    lv_obj_t *obj = lv_list_add_button(list, symbol, text);

    if (!obj || !lua_lvgl_push_obj(L, obj, LUA_LVGL_OBJ_LIST_BUTTON)) {
        if (obj) {
            lv_obj_delete(obj);
        }
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

/* --- Table --- */
typedef struct {
    uint32_t row;
    uint32_t col;
    const char *text;
} lua_lvgl_table_cell_init_t;

static int lua_lvgl_table(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"rows", "cols", "cells", "column_widths", NULL};
    int rows = 0, cols = 0;
    lua_lvgl_table_cell_init_t *cells = NULL;
    size_t cell_count = 0, cell_cap = 0;
    int32_t *col_widths = NULL;
    size_t col_width_count = 0;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "table", fields);
    if (has_opts) {
        rows = lua_lvgl_get_opt_int_field(L, 2, "rows", 0);
        cols = lua_lvgl_get_opt_int_field(L, 2, "cols", 0);
        if (rows < 0 || cols < 0) {
            return luaL_error(L, "lvgl table rows and cols must be non-negative");
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (common.has_opts) {
        lua_getfield(L, 2, "cells");
        if (!lua_isnil(L, -1)) {
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                lua_lvgl_free_common_opts(L, &common);
                return luaL_error(L, "lvgl table cells must be a table");
            }
            size_t r_len = lua_rawlen(L, -1);
            for (size_t r = 1; r <= r_len; r++) {
                lua_rawgeti(L, -1, (lua_Integer)r);
                if (!lua_istable(L, -1)) {
                    lua_pop(L, 2);
                    free(cells);
                    lua_lvgl_free_common_opts(L, &common);
                    return luaL_error(L, "lvgl table cell row must be a table");
                }
                size_t c_len = lua_rawlen(L, -1);
                for (size_t c = 1; c <= c_len; c++) {
                    lua_rawgeti(L, -1, (lua_Integer)c);
                    if (!lua_isnil(L, -1)) {
                        if (lua_type(L, -1) != LUA_TSTRING) {
                            lua_pop(L, 3);
                            free(cells);
                            lua_lvgl_free_common_opts(L, &common);
                            return luaL_error(L, "lvgl table cell value must be a string");
                        }
                        if (cell_count == cell_cap) {
                            size_t next_cap = cell_cap ? cell_cap * 2 : 16;
                            lua_lvgl_table_cell_init_t *grown = realloc(cells, next_cap * sizeof(*grown));
                            if (!grown) {
                                lua_pop(L, 3);
                                free(cells);
                                lua_lvgl_free_common_opts(L, &common);
                                return luaL_error(L, "lvgl table cells allocation failed");
                            }
                            cells = grown;
                            cell_cap = next_cap;
                        }
                        cells[cell_count].row = (uint32_t)(r - 1);
                        cells[cell_count].col = (uint32_t)(c - 1);
                        cells[cell_count].text = lua_tostring(L, -1);
                        cell_count++;
                    }
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "column_widths");
        if (!lua_isnil(L, -1)) {
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                free(cells);
                lua_lvgl_free_common_opts(L, &common);
                return luaL_error(L, "lvgl table column_widths must be a table");
            }
            col_width_count = lua_rawlen(L, -1);
            if (col_width_count > 0) {
                col_widths = calloc(col_width_count, sizeof(*col_widths));
                if (!col_widths) {
                    lua_pop(L, 1);
                    free(cells);
                    lua_lvgl_free_common_opts(L, &common);
                    return luaL_error(L, "lvgl table column_widths allocation failed");
                }
                for (size_t c = 1; c <= col_width_count; c++) {
                    lua_rawgeti(L, -1, (lua_Integer)c);
                    if (!lua_isinteger(L, -1)) {
                        lua_pop(L, 2);
                        free(col_widths);
                        free(cells);
                        lua_lvgl_free_common_opts(L, &common);
                        return luaL_error(L, "lvgl table column width must be an integer");
                    }
                    col_widths[c - 1] = (int32_t)lua_tointeger(L, -1);
                    lua_pop(L, 1);
                }
            }
        }
        lua_pop(L, 1);
    }

    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        free(col_widths);
        free(cells);
        lua_lvgl_free_common_opts(L, &common);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    const char *obj_error = NULL;
    lv_obj_t *parent = lua_lvgl_validate_ud_locked(parent_ud, NULL, &obj_error);
    if (!parent) {
        lua_lvgl_unlock(L);
        free(col_widths);
        free(cells);
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "%s", obj_error);
    }
    lv_obj_t *obj = lv_table_create(parent);
    if (!obj) {
        lua_lvgl_unlock(L);
        free(col_widths);
        free(cells);
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "lvgl table create failed");
    }
    if (rows > 0) {
        lv_table_set_row_count(obj, (uint32_t)rows);
    }
    if (cols > 0) {
        lv_table_set_column_count(obj, (uint32_t)cols);
    }
    for (size_t i = 0; i < cell_count; i++) {
        lv_table_set_cell_value(obj, cells[i].row, cells[i].col, cells[i].text);
    }
    for (size_t c = 0; c < col_width_count; c++) {
        lv_table_set_column_width(obj, (uint32_t)c, col_widths[c]);
    }
    free(col_widths);
    free(cells);
    int ret = lua_lvgl_finish_widget_create(L, obj, LUA_LVGL_OBJ_TABLE, &common);
    lua_lvgl_unlock(L);
    return ret;
}

int lua_lvgl_table_set_cell(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int row = (int)luaL_checkinteger(L, 2);
    int col = (int)luaL_checkinteger(L, 3);
    const char *text = luaL_checkstring(L, 4);

    luaL_argcheck(L, row > 0 && col > 0, 2, "row and col are 1-based and must be positive");
    lv_obj_t *table = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TABLE);
    lv_table_set_cell_value(table, (uint32_t)(row - 1), (uint32_t)(col - 1), text);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_table_get_cell(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int row = (int)luaL_checkinteger(L, 2);
    int col = (int)luaL_checkinteger(L, 3);
    char buf[128] = {0};
    char *heap = NULL;
    bool copy_ok = true;

    luaL_argcheck(L, row > 0 && col > 0, 2, "row and col are 1-based and must be positive");
    lv_obj_t *table = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_TABLE);
    const char *value = lv_table_get_cell_value(table, (uint32_t)(row - 1), (uint32_t)(col - 1));
    copy_ok = lua_lvgl_copy_text_locked(value, buf, sizeof(buf), &heap);
    lua_lvgl_unlock(L);
    return lua_lvgl_push_copied_text(L, copy_ok, buf, heap);
}

/* --- Canvas --- */
static int lua_lvgl_canvas(lua_State *L)
{
#if LV_USE_CANVAS
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"color_format", NULL};
    lv_color_format_t cf = LV_COLOR_FORMAT_RGB565;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "canvas", fields);
    if (has_opts && lua_lvgl_has_field(L, 2, "color_format")) {
        if (parse_canvas_cf(lua_lvgl_get_opt_string_field(L, 2, "color_format"), &cf) != ESP_OK) {
            return luaL_error(L, "lvgl canvas color_format is invalid");
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (common.has_w != common.has_h) {
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "lvgl canvas needs both w and h to allocate a buffer");
    }
    if (common.has_w && (LV_COORD_IS_SPEC(common.w) || LV_COORD_IS_SPEC(common.h))) {
        lua_lvgl_free_common_opts(L, &common);
        return luaL_error(L, "lvgl canvas w and h must be integer pixels");
    }

    lua_lvgl_canvas_ext_t *cext = NULL;
    if (common.has_w && common.has_h) {
        if (common.w <= 0 || common.h <= 0) {
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl canvas dimensions are invalid");
        }
        uint32_t stride = lv_draw_buf_width_to_stride((uint32_t)common.w, cf);
        if (stride == 0 || stride > UINT16_MAX || (size_t)common.h > SIZE_MAX / stride) {
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl canvas dimensions are invalid");
        }
        size_t size = (size_t)stride * (size_t)common.h;
        void *buf = heap_caps_calloc(1, size, MALLOC_CAP_DEFAULT);
        cext = calloc(1, sizeof(*cext));
        if (!buf || !cext) {
            free(buf);
            free(cext);
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl canvas buffer allocation failed");
        }
        cext->buf = buf;
        cext->size = size;
        cext->width = common.w;
        cext->height = common.h;
    }

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_canvas_create, "canvas",
                                                &common, cext, cext ? canvas_ext_free : NULL);
    if (cext) {
        lv_canvas_set_buffer(obj, cext->buf, cext->width, cext->height, cf);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_CANVAS, &common,
                                                cext, cext ? canvas_ext_free : NULL);
#else
    return luaL_error(L, "lvgl canvas is not enabled in firmware");
#endif
}

int lua_lvgl_canvas_fill_bg(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_color_t color;
    lv_opa_t opa = LV_OPA_COVER;

    if (!lua_isnoneornil(L, 3)) {
        lua_Integer raw = luaL_checkinteger(L, 3);
        luaL_argcheck(L, raw >= 0 && raw <= 255, 3, "opa must be in [0, 255]");
        opa = (lv_opa_t)raw;
    }
    if (lua_lvgl_parse_color(L, 2, &color) != ESP_OK) {
        return luaL_error(L, "lvgl color must be a 0xRRGGBB number or '#RRGGBB' string");
    }
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CANVAS);
    lv_canvas_fill_bg(obj, color, opa);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_canvas_set_px(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int x = (int)luaL_checkinteger(L, 2);
    int y = (int)luaL_checkinteger(L, 3);
    lv_color_t color;
    lv_opa_t opa = LV_OPA_COVER;

    if (!lua_isnoneornil(L, 5)) {
        lua_Integer raw = luaL_checkinteger(L, 5);
        luaL_argcheck(L, raw >= 0 && raw <= 255, 5, "opa must be in [0, 255]");
        opa = (lv_opa_t)raw;
    }
    if (lua_lvgl_parse_color(L, 4, &color) != ESP_OK) {
        return luaL_error(L, "lvgl color must be a 0xRRGGBB number or '#RRGGBB' string");
    }
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CANVAS);
    lv_canvas_set_px(obj, x, y, color, opa);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_canvas_get_px(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t x = (int32_t)luaL_checkinteger(L, 2);
    int32_t y = (int32_t)luaL_checkinteger(L, 3);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CANVAS);
    lv_color32_t color = lv_canvas_get_px(obj, x, y);

    lua_lvgl_unlock(L);
    lua_newtable(L);
    lua_pushinteger(L, color.red); lua_setfield(L, -2, "r");
    lua_pushinteger(L, color.green); lua_setfield(L, -2, "g");
    lua_pushinteger(L, color.blue); lua_setfield(L, -2, "b");
    lua_pushinteger(L, color.alpha); lua_setfield(L, -2, "a");
    return 1;
}

int lua_lvgl_canvas_set_rgb565_data(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    size_t src_len = 0;
    const uint8_t *src = (const uint8_t *)luaL_checklstring(L, 2, &src_len);
    const char *order = lua_isnoneornil(L, 3) ? "le" : luaL_checkstring(L, 3);
    bool swap = false;

    if (strcmp(order, "le") == 0 || strcmp(order, "native") == 0) {
        swap = false;
    } else if (strcmp(order, "be") == 0 || strcmp(order, "swap") == 0) {
        swap = true;
    } else {
        return luaL_error(L, "lvgl canvas rgb565 byte order must be le, native, be, or swap");
    }

    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CANVAS);
    lua_lvgl_canvas_ext_t *cext = (lua_lvgl_canvas_ext_t *)ud->record->ext;
    if (!cext || !cext->buf || cext->size == 0) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl canvas buffer is not initialized");
    }
    int32_t w = cext->width > 0 ? cext->width : lv_obj_get_width(obj);
    int32_t h = cext->height > 0 ? cext->height : lv_obj_get_height(obj);
    if (w <= 0 || h <= 0) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl canvas has invalid size");
    }
    size_t src_stride = (size_t)w * 2;
    size_t expected_len = src_stride * (size_t)h;
    uint32_t dst_stride = lv_draw_buf_width_to_stride((uint32_t)w, LV_COLOR_FORMAT_RGB565);
    size_t needed_len = (size_t)dst_stride * (size_t)h;
    if (src_len != expected_len) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl canvas rgb565 data length mismatch: got %d, expected %d", (int)src_len, (int)expected_len);
    }
    if (cext->size < needed_len) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl canvas buffer is too small");
    }
    uint8_t *dst = (uint8_t *)cext->buf;
    for (int32_t y = 0; y < h; y++) {
        const uint8_t *src_row = src + ((size_t)y * src_stride);
        uint8_t *dst_row = dst + ((size_t)y * dst_stride);
        if (!swap) {
            memcpy(dst_row, src_row, src_stride);
        } else {
            for (int32_t x = 0; x < w; x++) {
                dst_row[(size_t)x * 2] = src_row[(size_t)x * 2 + 1];
                dst_row[(size_t)x * 2 + 1] = src_row[(size_t)x * 2];
            }
        }
        if (dst_stride > src_stride) {
            memset(dst_row + src_stride, 0, (size_t)dst_stride - src_stride);
        }
    }
    lv_obj_invalidate(obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

/* --- Chart --- */
static bool validate_series_locked(const lua_lvgl_chart_series_ud_t *ud, const char **out_err)
{
    lua_lvgl_obj_record_t *rec = ud ? ud->chart_record : NULL;
    lua_lvgl_state_t *lv = rec ? rec->state : NULL;

    if (!lv || !lv->runtime_initialized || ud->generation != lv->generation ||
            !rec->valid || rec->generation != ud->generation || !rec->obj) {
        *out_err = "lvgl chart series has been deleted";
        return false;
    }
    return true;
}

static int lua_lvgl_chart(lua_State *L)
{
#if LV_USE_CHART
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"type", "update_mode", "point_count", "min", "max", NULL};
    lv_chart_type_t chart_type = LV_CHART_TYPE_LINE;
    lv_chart_update_mode_t update_mode = LV_CHART_UPDATE_MODE_SHIFT;
    bool has_pc = false;
    int point_count = 10, min_v = 0, max_v = 100;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "chart", fields);
    if (has_opts) {
        if (parse_chart_type(lua_lvgl_get_opt_string_field(L, 2, "type"), &chart_type) != ESP_OK ||
                parse_chart_update_mode(lua_lvgl_get_opt_string_field(L, 2, "update_mode"), &update_mode) != ESP_OK) {
            return luaL_error(L, "lvgl chart option is invalid");
        }
        if (lua_lvgl_has_field(L, 2, "point_count")) {
            has_pc = true;
            point_count = lua_lvgl_get_opt_int_field(L, 2, "point_count", 10);
            if (point_count <= 0) {
                return luaL_error(L, "lvgl option 'point_count' must be positive");
            }
        }
        min_v = lua_lvgl_get_opt_int_field(L, 2, "min", 0);
        max_v = lua_lvgl_get_opt_int_field(L, 2, "max", 100);
        if (max_v <= min_v) {
            return luaL_error(L, "lvgl option 'max' must be greater than 'min'");
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_chart_create, "chart", &common, NULL, NULL);
    lv_chart_set_type(obj, chart_type);
    lv_chart_set_update_mode(obj, update_mode);
    if (has_pc) {
        lv_chart_set_point_count(obj, (uint32_t)point_count);
    }
    lv_chart_set_axis_range(obj, LV_CHART_AXIS_PRIMARY_Y, min_v, max_v);
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_CHART, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl chart is not enabled in firmware");
#endif
}

int lua_lvgl_chart_add_series(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_color_t color;
    lv_chart_axis_t axis;

    if (lua_lvgl_parse_color(L, 2, &color) != ESP_OK) {
        return luaL_error(L, "lvgl color must be a 0xRRGGBB number or '#RRGGBB' string");
    }
    if (parse_chart_axis(lua_isnoneornil(L, 3) ? NULL : luaL_checkstring(L, 3), &axis) != ESP_OK) {
        return luaL_error(L, "lvgl chart axis is invalid");
    }

    lua_lvgl_chart_series_ud_t *series_ud = (lua_lvgl_chart_series_ud_t *)lua_newuserdata(L, sizeof(*series_ud));
    series_ud->chart_record = NULL;
    series_ud->series = NULL;
    series_ud->generation = 0;
    luaL_getmetatable(L, LUA_LVGL_CHART_SERIES_MT);
    lua_setmetatable(L, -2);

    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CHART);
    lv_chart_series_t *series = lv_chart_add_series(obj, color, axis);
    if (!series) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl chart add_series failed");
    }
    lua_lvgl_record_ref(ud->record);
    series_ud->chart_record = ud->record;
    series_ud->series = series;
    series_ud->generation = ud->record->state->generation;
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_chart_set_type(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_chart_type_t type;

    if (parse_chart_type(luaL_checkstring(L, 2), &type) != ESP_OK) {
        return luaL_error(L, "lvgl chart type is invalid");
    }
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CHART);
    lv_chart_set_type(obj, type);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_chart_set_point_count(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer count = luaL_checkinteger(L, 2);
    luaL_argcheck(L, count > 0, 2, "point_count must be positive");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CHART);

    lv_chart_set_point_count(obj, (uint32_t)count);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_chart_set_range(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int32_t min_v = (int32_t)luaL_checkinteger(L, 2);
    int32_t max_v = (int32_t)luaL_checkinteger(L, 3);
    lv_chart_axis_t axis;

    luaL_argcheck(L, max_v > min_v, 3, "max must be greater than min");
    if (parse_chart_axis(lua_isnoneornil(L, 4) ? NULL : luaL_checkstring(L, 4), &axis) != ESP_OK) {
        return luaL_error(L, "lvgl chart axis is invalid");
    }
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CHART);
    lv_chart_set_axis_range(obj, axis, min_v, max_v);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_chart_set_next_value(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_chart_series_ud_t *series_ud = (lua_lvgl_chart_series_ud_t *)luaL_checkudata(L, 2, LUA_LVGL_CHART_SERIES_MT);
    int32_t val = (int32_t)luaL_checkinteger(L, 3);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CHART);
    const char *ser_err = NULL;

    if (!validate_series_locked(series_ud, &ser_err) || series_ud->chart_record != ud->record) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", ser_err ? ser_err : "series does not belong to this chart");
    }
    lv_chart_set_next_value(obj, series_ud->series, val);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_chart_set_series_values(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_chart_series_ud_t *series_ud = (lua_lvgl_chart_series_ud_t *)luaL_checkudata(L, 2, LUA_LVGL_CHART_SERIES_MT);

    luaL_checktype(L, 3, LUA_TTABLE);
    size_t count = lua_rawlen(L, 3);
    int32_t *values = (int32_t *)calloc(count ? count : 1, sizeof(*values));
    if (!values) {
        return luaL_error(L, "lvgl chart values allocation failed");
    }
    for (size_t i = 1; i <= count; i++) {
        lua_rawgeti(L, 3, (lua_Integer)i);
        if (!lua_isinteger(L, -1)) {
            free(values);
            lua_pop(L, 1);
            return luaL_error(L, "lvgl chart series values must be integers");
        }
        values[i - 1] = (int32_t)lua_tointeger(L, -1);
        lua_pop(L, 1);
    }

    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        free(values);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_obj_type_t type;
    const char *obj_err = NULL;
    lv_obj_t *obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_err);
    if (!obj || type != LUA_LVGL_OBJ_CHART) {
        lua_lvgl_unlock(L);
        free(values);
        return luaL_error(L, "%s", obj ? "lvgl widget type mismatch" : obj_err);
    }
    const char *ser_err = NULL;
    if (!validate_series_locked(series_ud, &ser_err) || series_ud->chart_record != ud->record) {
        lua_lvgl_unlock(L);
        free(values);
        return luaL_error(L, "%s", ser_err ? ser_err : "series does not belong to this chart");
    }
    lv_chart_set_series_values(obj, series_ud->series, values, count);
    free(values);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_chart_refresh(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_CHART, lv_chart_refresh);
}

int lua_lvgl_chart_series_gc(lua_State *L)
{
    lua_lvgl_chart_series_ud_t *ud = (lua_lvgl_chart_series_ud_t *)lua_touserdata(L, 1);
    if (ud) {
        lua_lvgl_record_unref(ud->chart_record);
        ud->chart_record = NULL;
        ud->series = NULL;
    }
    return 0;
}

/* --- Calendar --- */
static int lua_lvgl_calendar(lua_State *L)
{
#if LV_USE_CALENDAR
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"today", "shown", "highlighted", "day_names", NULL};
    bool has_today = false, has_shown = false;
    lv_calendar_date_t today = {0};
    uint32_t shown_year = 0, shown_month = 0;
    lua_lvgl_calendar_ext_t *ext = NULL;

    char err_buf[160] = {0};

    bool has_opts = lua_lvgl_begin_opts(L, 2, "calendar", fields);
    if (has_opts) {
        lua_getfield(L, 2, "today");
        if (!lua_isnil(L, -1)) {
            has_today = true;
            if (!date_from_table_safe(L, -1, &today, err_buf, sizeof(err_buf))) {
                lua_pop(L, 1);
                return luaL_error(L, "%s", err_buf);
            }
        }
        lua_pop(L, 1);

        lua_getfield(L, 2, "shown");
        if (!lua_isnil(L, -1)) {
            has_shown = true;
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                return luaL_error(L, "lvgl calendar shown must be {year, month}");
            }
            lua_rawgeti(L, -1, 1);
            bool sy_ok = lua_isinteger(L, -1) != 0;
            lua_Integer sy = sy_ok ? lua_tointeger(L, -1) : 0;
            lua_pop(L, 1);
            lua_rawgeti(L, -1, 2);
            bool sm_ok = lua_isinteger(L, -1) != 0;
            lua_Integer sm = sm_ok ? lua_tointeger(L, -1) : 0;
            lua_pop(L, 1);
            if (!sy_ok || !sm_ok || sy < 1 || sy > 9999 || sm < 1 || sm > 12) {
                lua_pop(L, 1);
                return luaL_error(L, "lvgl calendar shown year/month is invalid");
            }
            shown_year = (uint32_t)sy;
            shown_month = (uint32_t)sm;
        }
        lua_pop(L, 1);
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (common.has_opts && (lua_lvgl_has_field(L, 2, "highlighted") || lua_lvgl_has_field(L, 2, "day_names"))) {
        ext = calloc(1, sizeof(*ext));
        if (!ext) {
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl calendar allocation failed");
        }
        if (lua_lvgl_has_field(L, 2, "highlighted")) {
            lua_getfield(L, 2, "highlighted");
            bool ok = build_dates_safe(L, -1, &ext->dates, &ext->date_count, err_buf, sizeof(err_buf));
            lua_pop(L, 1);
            if (!ok) {
                calendar_ext_free(ext);
                lua_lvgl_free_common_opts(L, &common);
                return luaL_error(L, "%s", err_buf);
            }
        }
        if (lua_lvgl_has_field(L, 2, "day_names")) {
            lua_getfield(L, 2, "day_names");
            bool ok = build_null_term_strings_safe(L, -1, &ext->day_names, &ext->day_name_count,
                                                   err_buf, sizeof(err_buf));
            lua_pop(L, 1);
            if (!ok) {
                calendar_ext_free(ext);
                lua_lvgl_free_common_opts(L, &common);
                return luaL_error(L, "%s", err_buf);
            }
            if (ext->day_name_count != 7) {
                calendar_ext_free(ext);
                lua_lvgl_free_common_opts(L, &common);
                return luaL_error(L, "lvgl calendar day_names requires 7 strings");
            }
        }
    }

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_calendar_create, "calendar",
                                                &common, ext, ext ? calendar_ext_free : NULL);
    if (has_today) {
        lv_calendar_set_today_date(obj, today.year, today.month, today.day);
    }
    if (has_shown) {
        lv_calendar_set_month_shown(obj, shown_year, shown_month);
    }
    if (ext && ext->dates) {
        lv_calendar_set_highlighted_dates(obj, ext->dates, ext->date_count);
    }
    if (ext && ext->day_names) {
        lv_calendar_set_day_names(obj, (const char **)ext->day_names);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_CALENDAR, &common,
                                                ext, ext ? calendar_ext_free : NULL);
#else
    return luaL_error(L, "lvgl calendar is not enabled in firmware");
#endif
}

int lua_lvgl_calendar_set_today(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer y = luaL_checkinteger(L, 2);
    lua_Integer m = luaL_checkinteger(L, 3);
    lua_Integer d = luaL_checkinteger(L, 4);

    luaL_argcheck(L, y >= 1 && y <= 9999 && m >= 1 && m <= 12 && d >= 1 && d <= 31, 2, "invalid date");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CALENDAR);
    lv_calendar_set_today_date(obj, (uint32_t)y, (uint32_t)m, (uint32_t)d);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_calendar_set_shown(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer y = luaL_checkinteger(L, 2);
    lua_Integer m = luaL_checkinteger(L, 3);

    luaL_argcheck(L, y >= 1 && y <= 9999 && m >= 1 && m <= 12, 2, "invalid year or month");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CALENDAR);
    lv_calendar_set_month_shown(obj, (uint32_t)y, (uint32_t)m);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_calendar_set_highlighted(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    size_t count = 0;
    lv_calendar_date_t *dates = NULL;
    char err_buf[160] = {0};

    if (!build_dates_safe(L, 2, &dates, &count, err_buf, sizeof(err_buf))) {
        return luaL_error(L, "%s", err_buf);
    }
    lua_lvgl_calendar_ext_t *spare_ext = calloc(1, sizeof(*spare_ext));
    if (!spare_ext) {
        free(dates);
        return luaL_error(L, "lvgl calendar allocation failed");
    }

    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        free(spare_ext);
        free(dates);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_obj_type_t type;
    const char *obj_err = NULL;
    lv_obj_t *obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_err);
    if (!obj || type != LUA_LVGL_OBJ_CALENDAR) {
        lua_lvgl_unlock(L);
        free(spare_ext);
        free(dates);
        return luaL_error(L, "%s", obj ? "lvgl widget type mismatch" : obj_err);
    }
    lua_lvgl_calendar_ext_t *ext = (lua_lvgl_calendar_ext_t *)ud->record->ext;
    lv_calendar_date_t *old_dates = NULL;
    if (!ext) {
        ext = spare_ext;
        lua_lvgl_record_set_ext(ud->record, ext, calendar_ext_free);
    } else {
        free(spare_ext);
        old_dates = ext->dates;
    }
    lv_calendar_set_highlighted_dates(obj, dates, count);
    ext->dates = dates;
    ext->date_count = count;
    free(old_dates);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_calendar_get_pressed_date(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_CALENDAR);
    lv_calendar_date_t date;
    lv_result_t res = lv_calendar_get_pressed_date(obj, &date);

    lua_lvgl_unlock(L);
    if (res != LV_RESULT_OK) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, date.year); lua_setfield(L, -2, "year");
    lua_pushinteger(L, date.month); lua_setfield(L, -2, "month");
    lua_pushinteger(L, date.day); lua_setfield(L, -2, "day");
    return 1;
}

/* --- Scale --- */
static int lua_lvgl_scale(lua_State *L)
{
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {
        "min", "max", "mode", "total_ticks", "major_tick_every", "label_show", "angle_range", "rotation", "text_src", NULL,
    };
    int min_v = 0, max_v = 100, total_ticks = 11, major_every = 5, angle_range = 270, rotation = 0;
    bool has_mode = false, has_ticks = false, has_major = false, has_label = false, label_show = true;
    bool has_angle = false, has_rot = false;
    lv_scale_mode_t mode = LV_SCALE_MODE_HORIZONTAL_BOTTOM;
    lua_lvgl_str_array_ext_t *txt_ext = NULL;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "scale", fields);
    if (has_opts) {
        min_v = lua_lvgl_get_opt_int_field(L, 2, "min", 0);
        max_v = lua_lvgl_get_opt_int_field(L, 2, "max", 100);
        if (max_v <= min_v) {
            return luaL_error(L, "lvgl option 'max' must be greater than 'min'");
        }
        if (lua_lvgl_has_field(L, 2, "mode")) {
            has_mode = true;
            if (lua_lvgl_parse_scale_mode(lua_lvgl_get_opt_string_field(L, 2, "mode"), &mode) != ESP_OK) {
                return luaL_error(L, "lvgl scale mode is invalid");
            }
        }
        if (lua_lvgl_has_field(L, 2, "total_ticks")) {
            has_ticks = true;
            total_ticks = lua_lvgl_get_opt_int_field(L, 2, "total_ticks", 11);
            if (total_ticks < 0) {
                return luaL_error(L, "lvgl option 'total_ticks' must be non-negative");
            }
        }
        if (lua_lvgl_has_field(L, 2, "major_tick_every")) {
            has_major = true;
            major_every = lua_lvgl_get_opt_int_field(L, 2, "major_tick_every", 5);
            if (major_every < 0) {
                return luaL_error(L, "lvgl option 'major_tick_every' must be non-negative");
            }
        }
        if (lua_lvgl_has_field(L, 2, "label_show")) {
            has_label = true;
            label_show = lua_lvgl_get_opt_bool_field(L, 2, "label_show", true);
        }
        if (lua_lvgl_has_field(L, 2, "angle_range")) {
            has_angle = true;
            angle_range = lua_lvgl_get_opt_int_field(L, 2, "angle_range", 270);
            if (angle_range < 0) {
                return luaL_error(L, "lvgl option 'angle_range' must be non-negative");
            }
        }
        if (lua_lvgl_has_field(L, 2, "rotation")) {
            has_rot = true;
            rotation = lua_lvgl_get_opt_int_field(L, 2, "rotation", 0);
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (common.has_opts && lua_lvgl_has_field(L, 2, "text_src")) {
        char err_buf[160] = {0};
        txt_ext = calloc(1, sizeof(*txt_ext));
        if (!txt_ext) {
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl scale allocation failed");
        }
        lua_getfield(L, 2, "text_src");
        bool ok = build_null_term_strings_safe(L, -1, &txt_ext->items, &txt_ext->count, err_buf, sizeof(err_buf));
        lua_pop(L, 1);
        if (!ok) {
            str_array_ext_free(txt_ext);
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "%s", err_buf);
        }
    }

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_scale_create, "scale",
                                                &common, txt_ext, txt_ext ? str_array_ext_free : NULL);
    lv_scale_set_range(obj, min_v, max_v);
    if (has_mode) {
        lv_scale_set_mode(obj, mode);
    }
    if (has_ticks) {
        lv_scale_set_total_tick_count(obj, (uint32_t)total_ticks);
    }
    if (has_major) {
        lv_scale_set_major_tick_every(obj, (uint32_t)major_every);
    }
    if (has_label) {
        lv_scale_set_label_show(obj, label_show);
    }
    if (has_angle) {
        lv_scale_set_angle_range(obj, (uint32_t)angle_range);
    }
    if (has_rot) {
        lv_scale_set_rotation(obj, rotation);
    }
    if (txt_ext) {
        lv_scale_set_text_src(obj, (const char **)txt_ext->items);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_SCALE, &common,
                                                txt_ext, txt_ext ? str_array_ext_free : NULL);
}

int lua_lvgl_scale_set_ticks(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int total = (int)luaL_checkinteger(L, 2);
    int major_every = (int)luaL_checkinteger(L, 3);
    bool has_label_show = !lua_isnoneornil(L, 4);
    bool label_show = true;

    luaL_argcheck(L, total >= 0 && major_every >= 0, 2, "tick counts must be non-negative");
    if (has_label_show) {
        luaL_checktype(L, 4, LUA_TBOOLEAN);
        label_show = lua_toboolean(L, 4) != 0;
    }
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_SCALE);
    lv_scale_set_total_tick_count(obj, (uint32_t)total);
    lv_scale_set_major_tick_every(obj, (uint32_t)major_every);
    if (has_label_show) {
        lv_scale_set_label_show(obj, label_show);
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_scale_set_text_src(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_str_array_ext_t *ext = calloc(1, sizeof(*ext));
    char err_buf[160] = {0};

    if (!ext) {
        return luaL_error(L, "lvgl scale allocation failed");
    }
    if (!build_null_term_strings_safe(L, 2, &ext->items, &ext->count, err_buf, sizeof(err_buf))) {
        str_array_ext_free(ext);
        return luaL_error(L, "%s", err_buf);
    }
    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        str_array_ext_free(ext);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lua_lvgl_obj_type_t type;
    const char *obj_err = NULL;
    lv_obj_t *obj = lua_lvgl_validate_ud_locked(ud, &type, &obj_err);
    if (!obj || type != LUA_LVGL_OBJ_SCALE) {
        lua_lvgl_unlock(L);
        str_array_ext_free(ext);
        return luaL_error(L, "%s", obj ? "lvgl widget type mismatch" : obj_err);
    }
    lv_scale_set_text_src(obj, (const char **)ext->items);
    lua_lvgl_record_set_ext(ud->record, ext, str_array_ext_free);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

/* --- Spangroup & Span --- */
static bool validate_span_locked(const lua_lvgl_span_ud_t *ud, const char **out_err)
{
    lua_lvgl_obj_record_t *rec = ud ? ud->group_record : NULL;
    lua_lvgl_state_t *lv = rec ? rec->state : NULL;

    if (!ud || !ud->valid || !ud->span || !lv || !lv->runtime_initialized ||
            ud->generation != lv->generation || !rec->valid || rec->generation != ud->generation ||
            !rec->obj) {
        *out_err = "lvgl span has been deleted";
        return false;
    }
    return true;
}

static int lua_lvgl_spangroup(lua_State *L)
{
#if LV_USE_SPAN
    lua_lvgl_obj_ud_t *parent_ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_common_opts_t common;
    static const char *const fields[] = {"mode", "overflow", "indent", "max_lines", "spans", NULL};
    lv_span_mode_t mode = LV_SPAN_MODE_FIXED;
    lv_span_overflow_t overflow = LV_SPAN_OVERFLOW_CLIP;
    bool has_indent = false, has_max_lines = false;
    int indent = 0, max_lines = -1;
    lua_lvgl_str_array_ext_t *spans_tmp = NULL;

    bool has_opts = lua_lvgl_begin_opts(L, 2, "spangroup", fields);
    if (has_opts) {
        if (parse_span_mode(lua_lvgl_get_opt_string_field(L, 2, "mode"), &mode) != ESP_OK ||
                parse_span_overflow(lua_lvgl_get_opt_string_field(L, 2, "overflow"), &overflow) != ESP_OK) {
            return luaL_error(L, "lvgl spangroup option is invalid");
        }
        if (lua_lvgl_has_field(L, 2, "indent")) {
            has_indent = true;
            indent = lua_lvgl_get_opt_int_field(L, 2, "indent", 0);
        }
        if (lua_lvgl_has_field(L, 2, "max_lines")) {
            has_max_lines = true;
            max_lines = lua_lvgl_get_opt_int_field(L, 2, "max_lines", -1);
        }
    }
    lua_lvgl_parse_common_opts_only(L, 2, &common);
    if (common.has_opts && lua_lvgl_has_field(L, 2, "spans")) {
        char err_buf[160] = {0};
        spans_tmp = calloc(1, sizeof(*spans_tmp));
        if (!spans_tmp) {
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "lvgl spangroup allocation failed");
        }
        lua_getfield(L, 2, "spans");
        bool ok = build_null_term_strings_safe(L, -1, &spans_tmp->items, &spans_tmp->count,
                                               err_buf, sizeof(err_buf));
        lua_pop(L, 1);
        if (!ok) {
            str_array_ext_free(spans_tmp);
            lua_lvgl_free_common_opts(L, &common);
            return luaL_error(L, "%s", err_buf);
        }
    }

    lv_obj_t *obj = lua_lvgl_lock_create_widget(L, parent_ud, lv_spangroup_create, "spangroup",
                                                &common, spans_tmp, spans_tmp ? str_array_ext_free : NULL);
    lv_spangroup_set_mode(obj, mode);
    lv_spangroup_set_overflow(obj, overflow);
    if (has_indent) {
        lv_spangroup_set_indent(obj, indent);
    }
    if (has_max_lines) {
        lv_spangroup_set_max_lines(obj, max_lines);
    }
    if (spans_tmp) {
        for (size_t i = 0; i < spans_tmp->count; i++) {
            lv_span_t *sp = lv_spangroup_add_span(obj);
            lv_spangroup_set_span_text(obj, sp, spans_tmp->items[i]);
        }
        str_array_ext_free(spans_tmp);
        lv_spangroup_refresh(obj);
    }
    return lua_lvgl_finish_widget_create_unlock(L, obj, LUA_LVGL_OBJ_SPANGROUP, &common, NULL, NULL);
#else
    return luaL_error(L, "lvgl spangroup is not enabled in firmware");
#endif
}

int lua_lvgl_spangroup_add_span(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *text = luaL_checkstring(L, 2);
    bool has_style = !lua_isnoneornil(L, 3);
    lua_lvgl_style_spec_t spec = {0};

    if (has_style) {
        lua_lvgl_parse_style_spec(L, 3, &spec);
    }

    lua_lvgl_span_ud_t *span_ud = (lua_lvgl_span_ud_t *)lua_newuserdata(L, sizeof(*span_ud));
    span_ud->group_record = NULL;
    span_ud->span = NULL;
    span_ud->generation = 0;
    span_ud->valid = false;
    luaL_getmetatable(L, LUA_LVGL_SPAN_MT);
    lua_setmetatable(L, -2);

    lv_obj_t *group = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_SPANGROUP);
    lv_span_t *span = lv_spangroup_add_span(group);
    if (!span) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl span allocation failed");
    }
    lv_spangroup_set_span_text(group, span, text);
    if (has_style) {
        const char *style_err = NULL;
        if (!lua_lvgl_apply_style_spec_to_style_locked(lua_lvgl_state(L), lv_span_get_style(span), &spec, &style_err)) {
            lv_spangroup_delete_span(group, span);
            lua_lvgl_unlock(L);
            return luaL_error(L, "%s", style_err);
        }
    }
    lv_spangroup_refresh(group);
    lua_lvgl_record_ref(ud->record);
    span_ud->group_record = ud->record;
    span_ud->span = span;
    span_ud->generation = ud->record->state->generation;
    span_ud->valid = true;
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_spangroup_get_span_count(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *group = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_SPANGROUP);
    uint32_t count = lv_spangroup_get_span_count(group);

    lua_lvgl_unlock(L);
    lua_pushinteger(L, count);
    return 1;
}

int lua_lvgl_spangroup_refresh(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *group = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_SPANGROUP);

    lv_spangroup_refresh(group);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_span_set_text(lua_State *L)
{
    lua_lvgl_span_ud_t *ud = (lua_lvgl_span_ud_t *)luaL_checkudata(L, 1, LUA_LVGL_SPAN_MT);
    const char *text = luaL_checkstring(L, 2);
    esp_err_t err = lua_lvgl_lock(L);
    const char *span_err = NULL;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!validate_span_locked(ud, &span_err)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", span_err);
    }
    lv_spangroup_set_span_text(ud->group_record->obj, ud->span, text);
    lv_spangroup_refresh(ud->group_record->obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_span_get_text(lua_State *L)
{
    lua_lvgl_span_ud_t *ud = (lua_lvgl_span_ud_t *)luaL_checkudata(L, 1, LUA_LVGL_SPAN_MT);
    esp_err_t err = lua_lvgl_lock(L);
    const char *span_err = NULL;
    char buf[256] = {0};
    char *heap = NULL;
    bool copy_ok = true;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!validate_span_locked(ud, &span_err)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", span_err);
    }
    const char *text = lv_span_get_text(ud->span);
    copy_ok = lua_lvgl_copy_text_locked(text, buf, sizeof(buf), &heap);
    lua_lvgl_unlock(L);
    return lua_lvgl_push_copied_text(L, copy_ok, buf, heap);
}

int lua_lvgl_span_set_style(lua_State *L)
{
    lua_lvgl_span_ud_t *ud = (lua_lvgl_span_ud_t *)luaL_checkudata(L, 1, LUA_LVGL_SPAN_MT);
    lua_lvgl_style_spec_t spec;
    const char *span_err = NULL;

    lua_lvgl_parse_style_spec(L, 2, &spec);
    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!validate_span_locked(ud, &span_err) ||
            !lua_lvgl_apply_style_spec_to_style_locked(lua_lvgl_state(L), lv_span_get_style(ud->span), &spec, &span_err)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", span_err);
    }
    lv_spangroup_refresh(ud->group_record->obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_span_delete(lua_State *L)
{
    lua_lvgl_span_ud_t *ud = (lua_lvgl_span_ud_t *)luaL_checkudata(L, 1, LUA_LVGL_SPAN_MT);
    esp_err_t err = lua_lvgl_lock(L);
    const char *span_err = NULL;

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!validate_span_locked(ud, &span_err)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", span_err);
    }
    lv_spangroup_delete_span(ud->group_record->obj, ud->span);
    lv_spangroup_refresh(ud->group_record->obj);
    ud->valid = false;
    ud->span = NULL;
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_span_gc(lua_State *L)
{
    lua_lvgl_span_ud_t *ud = (lua_lvgl_span_ud_t *)lua_touserdata(L, 1);
    if (ud) {
        lua_lvgl_record_unref(ud->group_record);
        ud->valid = false;
        ud->span = NULL;
        ud->group_record = NULL;
    }
    return 0;
}

const luaL_Reg lua_lvgl_data_widget_funcs[] = {
    {"list", lua_lvgl_list},
    {"table", lua_lvgl_table},
    {"canvas", lua_lvgl_canvas},
    {"chart", lua_lvgl_chart},
    {"calendar", lua_lvgl_calendar},
    {"scale", lua_lvgl_scale},
    {"spangroup", lua_lvgl_spangroup},
    {NULL, NULL},
};
