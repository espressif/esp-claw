/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "lua_module_lvgl.h"

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_module.h"
#include "claw_lua_ipc.h"
#include "claw_utils_font.h"
#include "display_service.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lv_eaf.h"
#include "lvgl.h"

#ifdef __EMSCRIPTEN__
#ifndef LV_CHART_TYPE_CURVE
#define LV_CHART_TYPE_CURVE LV_CHART_TYPE_LINE
#endif
#ifndef LV_CHART_TYPE_STACKED
#define LV_CHART_TYPE_STACKED LV_CHART_TYPE_BAR
#endif
static inline void lua_lvgl_web_spinner_set_anim_duration(lv_obj_t *obj, uint32_t duration)
{
    (void)obj;
    (void)duration;
}

static inline void lua_lvgl_web_spinner_set_arc_sweep(lv_obj_t *obj, uint32_t sweep)
{
    (void)obj;
    (void)sweep;
}

static inline void lua_lvgl_web_tabview_set_tab_text(lv_obj_t *tv, uint32_t index, const char *text)
{
    (void)tv;
    (void)index;
    (void)text;
}
#define lv_spinner_set_anim_duration lua_lvgl_web_spinner_set_anim_duration
#define lv_spinner_set_arc_sweep lua_lvgl_web_spinner_set_arc_sweep
#define lv_tabview_set_tab_text lua_lvgl_web_tabview_set_tab_text
#endif

#define LUA_MODULE_LVGL_NAME "lvgl"
#define LUA_MODULE_LVGL_DEFAULT_BUFFER_LINES 40
#define LUA_MODULE_LVGL_DEFAULT_TICK_MS 5
#define LUA_MODULE_LVGL_DEFAULT_TASK_PERIOD_MS 10
#define LUA_MODULE_LVGL_FS_LETTER 'D'
#define LUA_MODULE_LVGL_PATH_MAX 256
#define LUA_LVGL_FONT_MT "lvgl.font"
#define LUA_LVGL_STYLE_MT "lvgl.style"
#define LUA_LVGL_CHART_SERIES_MT "lvgl.chart.series"
#define LUA_LVGL_SPAN_MT "lvgl.span"
#define LUA_MODULE_LVGL_DEFAULT_FONT_PATH "fonts/NotoSansSC-Regular-sub.ttf"

typedef enum {
    LUA_LVGL_OBJ_ANY = -1,
    LUA_LVGL_OBJ_GENERIC = 0,
    LUA_LVGL_OBJ_SCREEN,
    LUA_LVGL_OBJ_CONTAINER,
    LUA_LVGL_OBJ_LABEL,
    LUA_LVGL_OBJ_BUTTON,
    LUA_LVGL_OBJ_BAR,
    LUA_LVGL_OBJ_SLIDER,
    LUA_LVGL_OBJ_IMAGE,
    LUA_LVGL_OBJ_LINE,
    LUA_LVGL_OBJ_ARC,
    LUA_LVGL_OBJ_QRCODE,
    LUA_LVGL_OBJ_SPINNER,
    LUA_LVGL_OBJ_SCALE,
    LUA_LVGL_OBJ_CHECKBOX,
    LUA_LVGL_OBJ_SWITCH,
    LUA_LVGL_OBJ_DROPDOWN,
    LUA_LVGL_OBJ_ROLLER,
    LUA_LVGL_OBJ_KEYBOARD,
    LUA_LVGL_OBJ_LIST,
    LUA_LVGL_OBJ_LIST_TEXT,
    LUA_LVGL_OBJ_LIST_BUTTON,
    LUA_LVGL_OBJ_TEXTAREA,
    LUA_LVGL_OBJ_TABLE,
    LUA_LVGL_OBJ_BUTTONMATRIX,
    LUA_LVGL_OBJ_CALENDAR,
    LUA_LVGL_OBJ_CANVAS,
    LUA_LVGL_OBJ_CHART,
    LUA_LVGL_OBJ_IMAGEBUTTON,
    LUA_LVGL_OBJ_LED,
    LUA_LVGL_OBJ_MENU,
    LUA_LVGL_OBJ_MENU_PAGE,
    LUA_LVGL_OBJ_MENU_CONT,
    LUA_LVGL_OBJ_MENU_SECTION,
    LUA_LVGL_OBJ_MENU_SEPARATOR,
    LUA_LVGL_OBJ_MSGBOX,
    LUA_LVGL_OBJ_MSGBOX_CHILD,
    LUA_LVGL_OBJ_SPANGROUP,
    LUA_LVGL_OBJ_SPINBOX,
    LUA_LVGL_OBJ_TABVIEW,
    LUA_LVGL_OBJ_TAB_PAGE,
    LUA_LVGL_OBJ_TILEVIEW,
    LUA_LVGL_OBJ_TILE,
    LUA_LVGL_OBJ_WINDOW,
    LUA_LVGL_OBJ_WINDOW_CHILD,
    LUA_LVGL_OBJ_EAF,
} lua_lvgl_obj_type_t;

struct lua_lvgl_obj_record;
typedef struct lua_lvgl_state lua_lvgl_state_t;

typedef struct lua_lvgl_event_sub {
    int callback_ref;
    lv_event_code_t code;
    const char *event_name;
    struct lua_lvgl_obj_record *record;
    struct lua_lvgl_event_sub *next;
    struct lua_lvgl_event_sub *queue_next;
    bool queued;
    bool dead;
    bool oneshot;
    bool synthetic;
    bool dispatched_synthetic;
    bool has_point;
    bool dispatched_has_point;
    int32_t pt_x;
    int32_t pt_y;
    int32_t dispatched_pt_x;
    int32_t dispatched_pt_y;
    lv_dir_t gesture_dir;
    lv_dir_t dispatched_gesture_dir;
    int64_t queued_us;
    int64_t dispatched_queued_us;
} lua_lvgl_event_sub_t;

typedef struct lua_lvgl_pending_unref {
    int ref;
    struct lua_lvgl_pending_unref *next;
} lua_lvgl_pending_unref_t;

typedef struct {
    int32_t *cols;
    int32_t *rows;
} lua_lvgl_grid_tracks_t;

typedef void (*lua_lvgl_ext_free_fn)(void *ext);

typedef struct lua_lvgl_obj_record {
    atomic_uint refs;
    lua_lvgl_state_t *state;
    lv_obj_t *obj;
    void *ext;
    lua_lvgl_ext_free_fn ext_free;
    lua_lvgl_grid_tracks_t *grid;
    uint32_t generation;
    uint32_t diagnostic_id;
    lua_lvgl_obj_type_t type;
    bool valid;
    bool owned;
    lua_lvgl_event_sub_t *events;
    struct lua_lvgl_obj_record *next;
} lua_lvgl_obj_record_t;

typedef struct {
    lua_lvgl_obj_record_t *record;
} lua_lvgl_obj_ud_t;

/* TTF file bytes shared by every font loaded from the same path. */
typedef struct {
    char *path;
    claw_utils_font_t asset;
    uint32_t refs;
} lua_lvgl_font_data_t;

typedef struct lua_lvgl_font_record {
    atomic_uint refs;
    lua_lvgl_state_t *state;
    lv_font_t *font;
    lua_lvgl_font_data_t *data;
    struct lua_lvgl_font_record *fallback_record;
    uint32_t generation;
    bool valid;
    struct lua_lvgl_font_record *next;
} lua_lvgl_font_record_t;

typedef struct {
    lua_lvgl_font_record_t *record;
} lua_lvgl_font_ud_t;

#define LUA_LVGL_MAX_TRANSITION_PROPS 8
#define LUA_LVGL_KB_USER_MAP_COUNT    4

/* Session-managed shared lv_style_t; stays alive until objects are destroyed on deinit. */
typedef struct lua_lvgl_style_record {
    lv_style_t style;
    lv_style_transition_dsc_t transition;
    lv_style_prop_t transition_props[LUA_LVGL_MAX_TRANSITION_PROPS + 1];
    bool has_transition;
    lua_lvgl_state_t *state;
    uint32_t generation;
    bool valid;
    struct lua_lvgl_style_record *next;
} lua_lvgl_style_record_t;

typedef struct {
    lua_lvgl_style_record_t *record;
} lua_lvgl_style_ud_t;

struct lua_lvgl_state {
    SemaphoreHandle_t mutex;
    bool runtime_initialized;
    display_service_session_handle_t display_session;
    lv_display_t *display;
    lv_obj_t *root_screen;
    lv_obj_t *top_layer;
    char **kb_map_items[LUA_LVGL_KB_USER_MAP_COUNT];
    size_t kb_map_count[LUA_LVGL_KB_USER_MAP_COUNT];
    lv_buttonmatrix_ctrl_t *kb_map_ctrl[LUA_LVGL_KB_USER_MAP_COUNT];
    int width;
    int height;
    uint32_t generation;
    lua_State *runtime_owner;
    claw_lua_ipc_handle_t ipc_owner;
    claw_lua_runtime_handle_t runtime;
    char job_id[CLAW_LUA_JOB_ID_SIZE];
    uint32_t next_diagnostic_id;
    bool synthetic_dispatch;
    bool records_dirty;
    bool exclusive_locked;
    lua_lvgl_obj_record_t *records;
    lua_lvgl_obj_record_t **obj_buckets;
    size_t obj_bucket_cap;
    size_t obj_bucket_count;
    size_t obj_bucket_used;
    lua_lvgl_event_sub_t *event_queue_head;
    lua_lvgl_event_sub_t *event_queue_tail;
    atomic_bool has_events;
    lua_lvgl_pending_unref_t *pending_unrefs;
    lua_lvgl_font_record_t *fonts;
    lua_lvgl_font_record_t *default_font;
    lua_lvgl_style_record_t *styles;
    char data_root[LUA_MODULE_LVGL_PATH_MAX];
};

/* Pre-parsed style specification produced before acquiring the LVGL mutex. */
typedef struct {
    uint64_t mask;
    lv_color_t bg_color;
    lv_color_t bg_grad_color;
    lv_color_t border_color;
    lv_color_t shadow_color;
    lv_color_t outline_color;
    lv_color_t text_color;
    lv_color_t line_color;
    lv_color_t arc_color;
    lv_color_t image_recolor;
    lv_opa_t bg_opa;
    lv_opa_t opa;
    lv_opa_t border_opa;
    lv_opa_t shadow_opa;
    lv_opa_t outline_opa;
    lv_opa_t text_opa;
    lv_opa_t line_opa;
    lv_opa_t arc_opa;
    lv_opa_t image_opa;
    lv_opa_t image_recolor_opa;
    int32_t bg_main_stop;
    int32_t bg_grad_stop;
    int32_t radius;
    int32_t border_width;
    int32_t pad;
    int32_t pad_top;
    int32_t pad_bottom;
    int32_t pad_left;
    int32_t pad_right;
    int32_t pad_row;
    int32_t pad_column;
    int32_t shadow_width;
    int32_t shadow_offset_x;
    int32_t shadow_offset_y;
    int32_t shadow_spread;
    int32_t outline_width;
    int32_t outline_pad;
    int32_t text_line_space;
    int32_t text_letter_space;
    int32_t line_width;
    int32_t line_dash_width;
    int32_t line_dash_gap;
    int32_t arc_width;
    int32_t w;
    int32_t h;
    int32_t min_width;
    int32_t max_width;
    int32_t min_height;
    int32_t max_height;
    int32_t translate_x;
    int32_t translate_y;
    int32_t transform_scale;
    int32_t transform_rotation;
    int32_t transform_pivot_x;
    int32_t transform_pivot_y;
    lv_grad_dir_t bg_grad_dir;
    lv_border_side_t border_side;
    lv_text_align_t text_align;
    lv_text_decor_t text_decor;
    bool clip_corner;
    bool line_rounded;
    bool arc_rounded;
    lua_lvgl_font_ud_t *font_ud;
} lua_lvgl_style_spec_t;

typedef struct lua_lvgl_style_entry {
    lv_style_selector_t selector;
    lua_lvgl_style_ud_t *shared_style;
    bool has_spec;
    lua_lvgl_style_spec_t spec;
} lua_lvgl_style_entry_t;

typedef struct {
    lua_lvgl_style_entry_t *entries;
    size_t count;
    size_t cap;
} lua_lvgl_style_list_t;

typedef struct {
    bool has_flow;
    lv_flex_flow_t flow;
    bool has_main;
    lv_flex_align_t main_align;
    bool has_cross;
    lv_flex_align_t cross_align;
    bool has_track;
    lv_flex_align_t track_align;
    bool has_grow;
    uint8_t grow;
} lua_lvgl_flex_spec_t;

typedef struct {
    int32_t *cols;
    int32_t *rows;
    bool has_col_align;
    lv_grid_align_t col_align;
    bool has_row_align;
    lv_grid_align_t row_align;
} lua_lvgl_grid_spec_t;

typedef struct {
    int col;
    int row;
    int col_span;
    int row_span;
    lv_grid_align_t col_align;
    lv_grid_align_t row_align;
} lua_lvgl_grid_cell_spec_t;

typedef struct {
    bool has_dir;
    lv_dir_t dir;
    bool has_scrollbar;
    lv_scrollbar_mode_t scrollbar;
    bool has_snap_x;
    lv_scroll_snap_t snap_x;
    bool has_snap_y;
    lv_scroll_snap_t snap_y;
} lua_lvgl_scroll_spec_t;

typedef struct {
    lv_obj_flag_t set_mask;
    lv_obj_flag_t clear_mask;
} lua_lvgl_flags_spec_t;

typedef struct {
    lv_state_t set_mask;
    lv_state_t clear_mask;
} lua_lvgl_states_spec_t;

typedef struct lua_lvgl_event_binding {
    lv_event_code_t code;
    const char *event_name;
    int callback_ref;
    struct lua_lvgl_event_binding *next;
} lua_lvgl_event_binding_t;

typedef struct {
    bool has_opts;
    bool has_pos;
    bool has_w;
    bool has_h;
    bool has_align;
    bool has_ext_click_area;
    int x;
    int y;
    int32_t w;
    int32_t h;
    int32_t ext_click_area;
    lv_align_t align;
    bool has_flex;
    lua_lvgl_flex_spec_t flex;
    bool has_grid;
    lua_lvgl_grid_spec_t grid;
    bool has_grid_cell;
    lua_lvgl_grid_cell_spec_t grid_cell;
    bool has_scroll;
    lua_lvgl_scroll_spec_t scroll;
    lua_lvgl_flags_spec_t flags;
    lua_lvgl_states_spec_t states;
    lua_lvgl_style_list_t styles;
    lua_lvgl_event_binding_t *event_bindings;
} lua_lvgl_common_opts_t;

/* State & lock helpers (lua_lvgl_runtime.c) */
esp_err_t lua_lvgl_state_create(claw_lua_runtime_handle_t runtime, const char *data_root, lua_lvgl_state_t **out_state);
void lua_lvgl_state_destroy(void *state);
lua_lvgl_state_t *lua_lvgl_state(lua_State *L);
esp_err_t lua_lvgl_state_lock(lua_lvgl_state_t *lv);
void lua_lvgl_state_unlock(lua_lvgl_state_t *lv);
esp_err_t lua_lvgl_lock(lua_State *L);
void lua_lvgl_unlock(lua_State *L);
int lua_lvgl_error_esp(lua_State *L, const char *what, esp_err_t err);
esp_err_t lua_lvgl_deinit_runtime(lua_lvgl_state_t *lv);
void lua_lvgl_exit_cleanup(lua_State *L);

/* Object lifecycle & validation (lua_lvgl_object.c) */
lua_lvgl_obj_ud_t *lua_lvgl_test_ud(lua_State *L, int index);
lua_lvgl_obj_ud_t *lua_lvgl_check_ud(lua_State *L, int index);
lv_obj_t *lua_lvgl_lock_object(lua_State *L, lua_lvgl_obj_ud_t *ud, lua_lvgl_obj_type_t expected);
int lua_lvgl_call_void_method(lua_State *L, lua_lvgl_obj_type_t expected, void (*fn)(lv_obj_t *));
void lua_lvgl_record_ref(lua_lvgl_obj_record_t *record);
void lua_lvgl_record_unref(lua_lvgl_obj_record_t *record);
void lua_lvgl_record_set_ext(lua_lvgl_obj_record_t *record, void *ext, void (*ext_free)(void *ext));
void lua_lvgl_record_release_resources(lua_lvgl_obj_record_t *record);
lua_lvgl_obj_ud_t *lua_lvgl_push_obj(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type);
lua_lvgl_obj_ud_t *lua_lvgl_push_obj_ex(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type, bool owned);
lua_lvgl_obj_ud_t *lua_lvgl_push_record(lua_State *L, lua_lvgl_obj_record_t *record);
lua_lvgl_obj_record_t *lua_lvgl_find_record_locked(const lua_lvgl_state_t *lv, const lv_obj_t *obj);
void lua_lvgl_record_index_clear_locked(lua_lvgl_state_t *lv);
lv_obj_t *lua_lvgl_validate_ud_locked(const lua_lvgl_obj_ud_t *ud,
                                      lua_lvgl_obj_type_t *out_type,
                                      const char **out_error);
void lua_lvgl_invalidate_records_locked(lua_lvgl_state_t *lv);
void lua_lvgl_sweep_records_locked(lua_lvgl_state_t *lv);
int lua_lvgl_obj_gc(lua_State *L);
int lua_lvgl_delete(lua_State *L);
int lua_lvgl_clean(lua_State *L);
int lua_lvgl_set_flag(lua_State *L);
int lua_lvgl_set_flags(lua_State *L);
int lua_lvgl_has_flag(lua_State *L);
int lua_lvgl_set_state(lua_State *L);
int lua_lvgl_set_states(lua_State *L);
int lua_lvgl_has_state(lua_State *L);
int lua_lvgl_move_foreground(lua_State *L);
int lua_lvgl_move_background(lua_State *L);
int lua_lvgl_move_to_index(lua_State *L);
int lua_lvgl_set_ext_click_area(lua_State *L);
int lua_lvgl_get_parent(lua_State *L);
int lua_lvgl_get_child_count(lua_State *L);
int lua_lvgl_get_child(lua_State *L);

/* Metatables (lua_lvgl_methods.c) */
const char *lua_lvgl_metatable_for_type(lua_lvgl_obj_type_t type);
void lua_lvgl_register_metatables(lua_State *L);
void lua_lvgl_register_handle_metatables(lua_State *L);

/* Parse helpers (lua_lvgl_parse.c) */
typedef struct {
    const char *name;
    int32_t value;
} lua_lvgl_enum_entry_t;
esp_err_t lua_lvgl_lookup_enum(const lua_lvgl_enum_entry_t *entries, size_t count, const char *value,
                               int32_t *out, bool has_default, int32_t default_val);
#define LUA_LVGL_ENUM_ASSIGN(err_var, entries, val, out_ptr, has_def, def_val) \
    do { \
        int32_t tmp_ = 0; \
        (err_var) = lua_lvgl_lookup_enum((entries), sizeof(entries) / sizeof((entries)[0]), \
                                         (val), &tmp_, (has_def), (int32_t)(def_val)); \
        if ((err_var) == ESP_OK) { \
            *(out_ptr) = tmp_; \
        } \
    } while (0)
int lua_lvgl_get_opt_int_field(lua_State *L, int index, const char *field, int default_value);
const char *lua_lvgl_get_opt_string_field(lua_State *L, int index, const char *field);
bool lua_lvgl_get_opt_bool_field(lua_State *L, int index, const char *field, bool default_value);
bool lua_lvgl_has_field(lua_State *L, int index, const char *field);
bool lua_lvgl_opt_table(lua_State *L, int index);
#define LUA_LVGL_OPT_FIELDS(...) ((const char *const *const[]) {__VA_ARGS__, NULL})
void lua_lvgl_check_opt_fields(lua_State *L, int index, const char *what, const char *const *const *lists);
esp_err_t lua_lvgl_parse_color(lua_State *L, int index, lv_color_t *out_color);
esp_err_t lua_lvgl_parse_color_alpha(lua_State *L, int index, lv_color_t *out_color, bool *out_has_alpha, lv_opa_t *out_alpha);
int32_t lua_lvgl_parse_coord(lua_State *L, int index, const char *field, bool allow_zero);
esp_err_t lua_lvgl_parse_align(const char *value, lv_align_t *out_align);
esp_err_t lua_lvgl_parse_selector(const char *str, bool allow_any, lv_style_selector_t *out_selector);
esp_err_t lua_lvgl_parse_flex_flow(const char *value, lv_flex_flow_t *out_flow);
esp_err_t lua_lvgl_parse_flex_align(const char *value, lv_flex_align_t *out_align);
esp_err_t lua_lvgl_parse_grid_align(const char *value, lv_grid_align_t *out_align);
esp_err_t lua_lvgl_parse_dir(const char *value, lv_dir_t *out_dir);
esp_err_t lua_lvgl_parse_scrollbar(const char *value, lv_scrollbar_mode_t *out_mode);
esp_err_t lua_lvgl_parse_scroll_snap(const char *value, lv_scroll_snap_t *out_snap);
esp_err_t lua_lvgl_parse_arc_mode(const char *value, lv_arc_mode_t *out_mode);
esp_err_t lua_lvgl_parse_bar_mode(const char *value, lv_bar_mode_t *out_mode);
esp_err_t lua_lvgl_parse_scale_mode(const char *value, lv_scale_mode_t *out_mode);
esp_err_t lua_lvgl_parse_keyboard_mode(const char *value, lv_keyboard_mode_t *out_mode);
esp_err_t lua_lvgl_parse_roller_mode(const char *value, lv_roller_mode_t *out_mode);
esp_err_t lua_lvgl_parse_label_long_mode(const char *value, lv_label_long_mode_t *out_mode);
esp_err_t lua_lvgl_parse_image_align(const char *value, lv_image_align_t *out_align);
esp_err_t lua_lvgl_parse_flag_name(const char *name, lv_obj_flag_t *out_flag);
esp_err_t lua_lvgl_parse_state_name(const char *name, lv_state_t *out_state);
void lua_lvgl_parse_flags_table(lua_State *L, int index, lua_lvgl_flags_spec_t *out);
void lua_lvgl_parse_states_table(lua_State *L, int index, lua_lvgl_states_spec_t *out);
void lua_lvgl_parse_flex_table(lua_State *L, int index, lua_lvgl_flex_spec_t *out);
void lua_lvgl_parse_grid_table(lua_State *L, int index, lua_lvgl_grid_spec_t *out);
bool lua_lvgl_parse_grid_table_safe(lua_State *L, int index, lua_lvgl_grid_spec_t *out, char *err, size_t err_sz);
void lua_lvgl_parse_grid_cell_table(lua_State *L, int index, lua_lvgl_grid_cell_spec_t *out);
void lua_lvgl_parse_scroll_table(lua_State *L, int index, lua_lvgl_scroll_spec_t *out);
bool lua_lvgl_build_options_string_safe(lua_State *L, int opts_index, const char *field, char **out_str, char *err, size_t err_sz);
char *lua_lvgl_build_options_string_arg(lua_State *L, int index);
bool lua_lvgl_begin_opts(lua_State *L, int index, const char *widget, const char *const *widget_fields);
void lua_lvgl_parse_common_opts_only(lua_State *L, int index, lua_lvgl_common_opts_t *out);
void lua_lvgl_parse_common_opts(lua_State *L, int index, const char *widget, const char *const *widget_fields, lua_lvgl_common_opts_t *out);
void lua_lvgl_free_common_opts(lua_State *L, lua_lvgl_common_opts_t *opts);
void lua_lvgl_apply_common_opts_locked(lua_lvgl_state_t *lv, lua_lvgl_obj_record_t *record, lua_lvgl_common_opts_t *opts, const char **out_error);

/* Style engine & shared styles (lua_lvgl_style.c) */
bool lua_lvgl_is_style_field_name(const char *name);
void lua_lvgl_parse_style_spec(lua_State *L, int index, lua_lvgl_style_spec_t *out);
bool lua_lvgl_parse_style_list_safe(lua_State *L, int index, lua_lvgl_style_list_t *out, char *err, size_t err_sz);
void lua_lvgl_free_style_list(lua_lvgl_style_list_t *list);
bool lua_lvgl_apply_style_spec_to_obj_locked(lua_lvgl_state_t *lv, lv_obj_t *obj, const lua_lvgl_style_spec_t *spec, lv_style_selector_t selector, const char **out_error);
bool lua_lvgl_apply_style_spec_to_style_locked(lua_lvgl_state_t *lv, lv_style_t *style, const lua_lvgl_style_spec_t *spec, const char **out_error);
bool lua_lvgl_apply_style_list_locked(lua_lvgl_state_t *lv, lv_obj_t *obj, const lua_lvgl_style_list_t *list, const char **out_error);
void lua_lvgl_register_style_metatable(lua_State *L);
void lua_lvgl_release_styles_locked(lua_lvgl_state_t *lv);
int lua_lvgl_set_style(lua_State *L);
int lua_lvgl_add_style(lua_State *L);
int lua_lvgl_remove_style(lua_State *L);
int lua_lvgl_remove_style_all(lua_State *L);
extern const luaL_Reg lua_lvgl_style_module_funcs[];

/* Layout & scrolling (lua_lvgl_layout.c) */
void lua_lvgl_apply_flex_spec_locked(lv_obj_t *obj, const lua_lvgl_flex_spec_t *spec);
void lua_lvgl_apply_grid_spec_locked(lua_lvgl_obj_record_t *record, lua_lvgl_grid_spec_t *spec);
void lua_lvgl_apply_grid_cell_spec_locked(lv_obj_t *obj, const lua_lvgl_grid_cell_spec_t *spec);
void lua_lvgl_apply_scroll_spec_locked(lv_obj_t *obj, const lua_lvgl_scroll_spec_t *spec);
int lua_lvgl_set_flex(lua_State *L);
int lua_lvgl_set_flex_grow(lua_State *L);
int lua_lvgl_set_grid(lua_State *L);
int lua_lvgl_set_grid_cell(lua_State *L);
int lua_lvgl_set_scroll(lua_State *L);
int lua_lvgl_scroll_to(lua_State *L);
int lua_lvgl_scroll_to_x(lua_State *L);
int lua_lvgl_scroll_to_y(lua_State *L);
int lua_lvgl_scroll_to_view(lua_State *L);
int lua_lvgl_get_scroll(lua_State *L);
int lua_lvgl_get_scroll_end(lua_State *L);
int lua_lvgl_align(lua_State *L);
int lua_lvgl_align_to(lua_State *L);
int lua_lvgl_center(lua_State *L);
int lua_lvgl_update_layout(lua_State *L);

/* Fonts & text measurement (lua_lvgl_font.c) */
esp_err_t lua_lvgl_set_data_root(lua_lvgl_state_t *lv, const char *data_root);
esp_err_t lua_lvgl_register_fs_locked(lua_lvgl_state_t *lv);
void lua_lvgl_release_fs_locked(lua_lvgl_state_t *lv);
void lua_lvgl_register_font_metatable(lua_State *L);
void lua_lvgl_release_fonts_locked(lua_lvgl_state_t *lv);
lua_lvgl_font_ud_t *lua_lvgl_check_font(lua_State *L, int index);
lv_font_t *lua_lvgl_validate_font_locked(lua_lvgl_state_t *lv, const lua_lvgl_font_ud_t *ud, const char **out_error);
void lua_lvgl_apply_default_font_locked(lua_lvgl_state_t *lv, lv_obj_t *obj);
extern const luaL_Reg lua_lvgl_font_module_funcs[];

/* Animations (lua_lvgl_anim.c) */
int lua_lvgl_obj_animate(lua_State *L);
int lua_lvgl_obj_stop_anim(lua_State *L);

/* Events (lua_lvgl_events.c) */
bool lua_lvgl_event_code_for_name(const char *name, lv_event_code_t *out, const char **out_canonical);
bool lua_lvgl_is_pointer_event(lv_event_code_t code);
bool lua_lvgl_parse_event_bindings_safe(lua_State *L, int index, lua_lvgl_event_binding_t **out_bindings, char *err, size_t err_sz);
void lua_lvgl_free_event_bindings(lua_State *L, lua_lvgl_event_binding_t *bindings);
void lua_lvgl_attach_event_bindings_locked(lua_lvgl_obj_record_t *record, lua_lvgl_event_binding_t *bindings);
void lua_lvgl_queue_oneshot_callback_locked(lua_lvgl_state_t *lv, int callback_ref, const char *event_name);
int lua_lvgl_obj_on(lua_State *L);
int lua_lvgl_obj_off(lua_State *L);
void lua_lvgl_record_release_events_locked(lua_lvgl_obj_record_t *record);
void lua_lvgl_queue_pending_unref_locked(lua_lvgl_state_t *lv, int ref);
lua_lvgl_pending_unref_t *lua_lvgl_take_pending_unrefs_locked(lua_lvgl_state_t *lv);
void lua_lvgl_unref_pending_list(lua_State *L, lua_lvgl_pending_unref_t *list);
void lua_lvgl_drain_pending_unrefs_locked(lua_lvgl_state_t *lv, lua_State *L);
void lua_lvgl_events_register_metatable(lua_State *L);

/* Value / geometry / text methods (lua_lvgl_value.c) */
lv_obj_t *lua_lvgl_find_child_by_class(lv_obj_t *parent, const lv_obj_class_t *cls);
bool lua_lvgl_copy_text_locked(const char *src, char *small, size_t small_sz, char **out_heap);
int lua_lvgl_push_copied_text(lua_State *L, bool ok, const char *small, char *heap);
int lua_lvgl_set_text(lua_State *L);
int lua_lvgl_get_text(lua_State *L);
int lua_lvgl_label_set_long_mode(lua_State *L);
int lua_lvgl_get_pos(lua_State *L);
int lua_lvgl_get_size(lua_State *L);
int lua_lvgl_get_value(lua_State *L);
int lua_lvgl_is_valid(lua_State *L);
int lua_lvgl_set_value(lua_State *L);
int lua_lvgl_set_start_value(lua_State *L);
int lua_lvgl_get_start_value(lua_State *L);
int lua_lvgl_set_range(lua_State *L);
int lua_lvgl_set_pos(lua_State *L);
int lua_lvgl_set_size(lua_State *L);
int lua_lvgl_set_width(lua_State *L);
int lua_lvgl_set_height(lua_State *L);
int lua_lvgl_dropdown_roller_set_options(lua_State *L);
int lua_lvgl_arc_set_angles(lua_State *L);
int lua_lvgl_arc_set_bg_angles(lua_State *L);
int lua_lvgl_arc_set_rotation(lua_State *L);
int lua_lvgl_keyboard_set_textarea(lua_State *L);
int lua_lvgl_keyboard_set_mode(lua_State *L);
int lua_lvgl_textarea_add_text(lua_State *L);
int lua_lvgl_textarea_delete_char(lua_State *L);
int lua_lvgl_textarea_set_cursor_pos(lua_State *L);
int lua_lvgl_textarea_set_placeholder(lua_State *L);
int lua_lvgl_textarea_set_password_mode(lua_State *L);
int lua_lvgl_textarea_get_password_mode(lua_State *L);

/* Image & Line (lua_lvgl_image.c, lua_lvgl_line.c) */
int lua_lvgl_image_set_pixels(lua_State *L);
int lua_lvgl_image_set_rotation(lua_State *L);
int lua_lvgl_image_set_pivot(lua_State *L);
int lua_lvgl_image_set_scale(lua_State *L);
int lua_lvgl_image_set_scale_x(lua_State *L);
int lua_lvgl_image_set_scale_y(lua_State *L);
int lua_lvgl_image_set_antialias(lua_State *L);
int lua_lvgl_image_set_inner_align(lua_State *L);
int lua_lvgl_line_set_points(lua_State *L);
bool lua_lvgl_build_line_points_safe(lua_State *L, int opts_index, lv_point_precise_t **out_points, uint32_t *out_count, char *err, size_t err_sz);
void *lua_lvgl_line_create_ext(lv_point_precise_t *points, uint32_t count, lua_lvgl_ext_free_fn *out_free);

/* Core widgets (lua_lvgl_widgets_core.c) */
int lua_lvgl_screen_load(lua_State *L);
int lua_lvgl_qrcode_set_data(lua_State *L);
int lua_lvgl_keyboard_set_map(lua_State *L);
lv_anim_path_cb_t lua_lvgl_parse_easing(const char *name, bool *ok);
void lua_lvgl_release_kb_maps_locked(lua_lvgl_state_t *lv);
/* Acquire the LVGL lock, validate parent, and create the widget; on_fail_ptr is freed only on error. */
lv_obj_t *lua_lvgl_lock_create_widget(lua_State *L, lua_lvgl_obj_ud_t *parent_ud, lv_obj_t *(*create_fn)(lv_obj_t *),
                                      const char *name, lua_lvgl_common_opts_t *common, void *on_fail_ptr,
                                      lua_lvgl_ext_free_fn on_fail_free);
int lua_lvgl_finish_widget_create(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type, lua_lvgl_common_opts_t *common);
int lua_lvgl_finish_widget_create_ex(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type, lua_lvgl_common_opts_t *common, void *ext, lua_lvgl_ext_free_fn ext_free);
int lua_lvgl_finish_widget_create_unlock(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type, lua_lvgl_common_opts_t *common, void *ext, lua_lvgl_ext_free_fn ext_free);

/* Data widgets (lua_lvgl_widgets_data.c) */
int lua_lvgl_list_add_text(lua_State *L);
int lua_lvgl_list_add_button(lua_State *L);
int lua_lvgl_table_set_cell(lua_State *L);
int lua_lvgl_table_get_cell(lua_State *L);
int lua_lvgl_canvas_fill_bg(lua_State *L);
int lua_lvgl_canvas_set_px(lua_State *L);
int lua_lvgl_canvas_get_px(lua_State *L);
int lua_lvgl_canvas_set_rgb565_data(lua_State *L);
int lua_lvgl_chart_add_series(lua_State *L);
int lua_lvgl_chart_set_type(lua_State *L);
int lua_lvgl_chart_set_point_count(lua_State *L);
int lua_lvgl_chart_set_range(lua_State *L);
int lua_lvgl_chart_set_next_value(lua_State *L);
int lua_lvgl_chart_set_series_values(lua_State *L);
int lua_lvgl_chart_refresh(lua_State *L);
int lua_lvgl_calendar_set_today(lua_State *L);
int lua_lvgl_calendar_set_shown(lua_State *L);
int lua_lvgl_calendar_set_highlighted(lua_State *L);
int lua_lvgl_calendar_get_pressed_date(lua_State *L);
int lua_lvgl_scale_set_ticks(lua_State *L);
int lua_lvgl_scale_set_text_src(lua_State *L);
int lua_lvgl_spangroup_add_span(lua_State *L);
int lua_lvgl_spangroup_get_span_count(lua_State *L);
int lua_lvgl_spangroup_refresh(lua_State *L);
int lua_lvgl_span_set_text(lua_State *L);
int lua_lvgl_span_get_text(lua_State *L);
int lua_lvgl_span_set_style(lua_State *L);
int lua_lvgl_span_delete(lua_State *L);
int lua_lvgl_span_gc(lua_State *L);
int lua_lvgl_chart_series_gc(lua_State *L);

/* Navigation & input widgets (lua_lvgl_widgets_nav.c) */
int lua_lvgl_buttonmatrix_set_map(lua_State *L);
int lua_lvgl_buttonmatrix_set_selected(lua_State *L);
int lua_lvgl_buttonmatrix_get_selected(lua_State *L);
int lua_lvgl_buttonmatrix_get_button_text(lua_State *L);
int lua_lvgl_buttonmatrix_set_one_checked(lua_State *L);
int lua_lvgl_imagebutton_set_src(lua_State *L);
int lua_lvgl_imagebutton_set_button_state(lua_State *L);
int lua_lvgl_led_set_color(lua_State *L);
int lua_lvgl_led_set_brightness(lua_State *L);
int lua_lvgl_led_get_brightness(lua_State *L);
int lua_lvgl_led_turn_on(lua_State *L);
int lua_lvgl_led_turn_off(lua_State *L);
int lua_lvgl_led_toggle(lua_State *L);
int lua_lvgl_menu_page(lua_State *L);
int lua_lvgl_menu_cont(lua_State *L);
int lua_lvgl_menu_section(lua_State *L);
int lua_lvgl_menu_separator(lua_State *L);
int lua_lvgl_menu_set_page(lua_State *L);
int lua_lvgl_menu_set_sidebar_page(lua_State *L);
int lua_lvgl_menu_set_mode_header(lua_State *L);
int lua_lvgl_menu_set_root_back_button(lua_State *L);
int lua_lvgl_menu_clear_history(lua_State *L);
int lua_lvgl_msgbox_add_title(lua_State *L);
int lua_lvgl_msgbox_add_text(lua_State *L);
int lua_lvgl_msgbox_add_footer_button(lua_State *L);
int lua_lvgl_msgbox_add_close_button(lua_State *L);
int lua_lvgl_msgbox_close(lua_State *L);
int lua_lvgl_msgbox_close_async(lua_State *L);
int lua_lvgl_spinbox_set_step(lua_State *L);
int lua_lvgl_spinbox_get_step(lua_State *L);
int lua_lvgl_spinbox_increment(lua_State *L);
int lua_lvgl_spinbox_decrement(lua_State *L);
int lua_lvgl_spinbox_step_next(lua_State *L);
int lua_lvgl_spinbox_step_prev(lua_State *L);
int lua_lvgl_tabview_add_tab(lua_State *L);
int lua_lvgl_tabview_set_active(lua_State *L);
int lua_lvgl_tabview_get_active(lua_State *L);
int lua_lvgl_tabview_get_tab_count(lua_State *L);
int lua_lvgl_tabview_set_tab_text(lua_State *L);
int lua_lvgl_tileview_add_tile(lua_State *L);
int lua_lvgl_tileview_set_tile(lua_State *L);
int lua_lvgl_tileview_set_tile_by_index(lua_State *L);
int lua_lvgl_tileview_get_active_tile(lua_State *L);
int lua_lvgl_window_add_title(lua_State *L);
int lua_lvgl_window_add_button(lua_State *L);
int lua_lvgl_window_get_header(lua_State *L);
int lua_lvgl_window_get_content(lua_State *L);

/* EAF animation widget (lua_lvgl_eaf.c) */
int lua_lvgl_eaf_set_src(lua_State *L);
int lua_lvgl_eaf_set_src_data(lua_State *L);
int lua_lvgl_eaf_restart(lua_State *L);
int lua_lvgl_eaf_pause(lua_State *L);
int lua_lvgl_eaf_resume(lua_State *L);
int lua_lvgl_eaf_is_loaded(lua_State *L);
int lua_lvgl_eaf_get_loop_count(lua_State *L);
int lua_lvgl_eaf_set_loop_count(lua_State *L);
int lua_lvgl_eaf_get_total_frames(lua_State *L);
int lua_lvgl_eaf_get_current_frame(lua_State *L);
int lua_lvgl_eaf_set_frame_delay(lua_State *L);
int lua_lvgl_eaf_get_frame_delay(lua_State *L);
int lua_lvgl_eaf_set_loop_enabled(lua_State *L);
int lua_lvgl_eaf_get_loop_enabled(lua_State *L);

/* Diagnostics & symbols */
bool lua_lvgl_event_is_synthetic(lua_lvgl_state_t *lv, lv_event_t *event);
void lua_lvgl_push_symbol_table(lua_State *L);

/* Module-level function tables */
extern const luaL_Reg lua_lvgl_runtime_funcs[];
extern const luaL_Reg lua_lvgl_core_widget_funcs[];
extern const luaL_Reg lua_lvgl_data_widget_funcs[];
extern const luaL_Reg lua_lvgl_nav_widget_funcs[];
extern const luaL_Reg lua_lvgl_eaf_module_funcs[];
extern const luaL_Reg lua_lvgl_event_module_funcs[];
extern const luaL_Reg lua_lvgl_demo_module_funcs[];
extern const luaL_Reg lua_lvgl_diagnostic_funcs[];
