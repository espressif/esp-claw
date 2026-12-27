/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Snapshot native state under the UI locks; allocate/encode Lua values after unlocking.
#include "lua_lvgl_private.h"
#include <inttypes.h>
#include "claw_lua_value.h"
#include "esp_heap_caps.h"
#include "lua_image.h"

#define SCREENSHOT_BGR888_BYTES 3       /* LVGL RGB888 stores blue, green, red */
#define UI_NODE_MAX 256
#define UI_DEPTH_MAX 16
#define UI_TEXT_MAX 160

bool lua_lvgl_event_is_synthetic(lua_lvgl_state_t *lv, lv_event_t *event)
{
    (void)event;
    return lv->synthetic_dispatch;
}

typedef struct {
    uint32_t parent;
    int32_t x, y, width, height;
    int32_t value;
    bool hidden, disabled, checked, text_truncated, has_value;
    char target[18];
    char type[32];
    char text[UI_TEXT_MAX];
} ui_node_t;

typedef struct {
    ui_node_t *nodes;
    size_t count, capacity;
    bool truncated;
} ui_tree_t;

static int diagnostic_error(lua_State *L, esp_err_t err)
{
    if (err == ESP_ERR_NOT_FINISHED) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    return claw_lua_module_error(L, err == ESP_ERR_NOT_ALLOWED ? "forbidden" : err == ESP_ERR_TIMEOUT ? "busy" : "not_available",
                                 err == ESP_ERR_NOT_ALLOWED ? "UI job belongs to another session or runtime" : "no accessible active Lua LVGL session");
}

// Caller unlocks only on success. No Lua allocation while locks are held.
static esp_err_t diagnostic_lock(lua_State *L)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    if (claw_lua_ipc_background(L)) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        return ESP_ERR_NOT_FINISHED;
    }
    esp_err_t err = lua_lvgl_state_lock(lv);
    if (err != ESP_OK) {
        return err;
    }
    if (!lv->runtime_initialized || !lv->display || !display_service_session_is_valid(lv->display_session)) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!claw_lua_runtime_job_access(L, lv->job_id)) {
        err = ESP_ERR_NOT_ALLOWED;
    }
    if (err != ESP_OK) {
        lua_lvgl_state_unlock(lv);
    }
    return err;
}

static lua_Integer diagnostic_option(lua_State *L, int index, const char *name, lua_Integer fallback, lua_Integer maximum)
{
    if (lua_isnoneornil(L, index)) {
        return fallback;
    }
    luaL_checktype(L, index, LUA_TTABLE);
    lua_pushstring(L, name); lua_rawget(L, index);
    lua_Integer value = lua_isnil(L, -1) ? fallback : luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    luaL_argcheck(L, value > 0 && value <= maximum, index, "option outside supported range");
    return value;
}

static void diagnostic_target(char *buffer, size_t size, const lua_lvgl_obj_record_t *record)
{
    snprintf(buffer, size, "%08" PRIx32 "-%08" PRIx32, record->generation, record->diagnostic_id);
}

static void copy_utf8_text(ui_node_t *node, const char *text)
{
    if (!text) {
        return;
    }
    size_t length = strlen(text);
    node->text_truncated = length >= sizeof(node->text);
    // Keep the copied prefix valid UTF-8 when the byte budget cuts a character.
    size_t copied = length < sizeof(node->text) ? length : sizeof(node->text) - 1;
    if (copied < length) {
        while (copied && (((unsigned char)text[copied] & 0xc0) == 0x80)) {
            --copied;
        }
    }
    memcpy(node->text, text, copied);
    node->text[copied] = 0;
}

static void diagnostic_visit(const lua_lvgl_state_t *lv, ui_tree_t *tree, lv_obj_t *obj, uint32_t parent, unsigned depth)
{
    if (tree->count >= tree->capacity || depth > UI_DEPTH_MAX) {
        tree->truncated = true;
        return;
    }
    uint32_t index = (uint32_t)tree->count++;
    ui_node_t *node = &tree->nodes[index];
    node->parent = parent;
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    node->x = area.x1; node->y = area.y1;
    node->width = lv_area_get_width(&area); node->height = lv_area_get_height(&area);
    node->hidden = lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN);
    node->disabled = lv_obj_has_state(obj, LV_STATE_DISABLED);
    node->checked = lv_obj_has_state(obj, LV_STATE_CHECKED);
    strlcpy(node->type, "native", sizeof(node->type));
    lua_lvgl_obj_record_t *record = lua_lvgl_find_record_locked(lv, obj);
    if (record) {
        diagnostic_target(node->target, sizeof(node->target), record);
        const char *type = lua_lvgl_metatable_for_type(record->type);
        strlcpy(node->type, type + strlen("lvgl.obj."), sizeof(node->type));
    }
    if (lv_obj_check_type(obj, &lv_label_class)) {
        copy_utf8_text(node, lv_label_get_text(obj));
#if LV_USE_TEXTAREA
    } else if (lv_obj_check_type(obj, &lv_textarea_class)) {
        copy_utf8_text(node, lv_textarea_get_text(obj));
#endif
#if LV_USE_CHECKBOX
    } else if (lv_obj_check_type(obj, &lv_checkbox_class)) {
        copy_utf8_text(node, lv_checkbox_get_text(obj));
#endif
    }
#if LV_USE_SLIDER
    if (lv_obj_check_type(obj, &lv_slider_class)) {
        node->has_value = true;
        node->value = lv_slider_get_value(obj);
    } else
#endif
#if LV_USE_BAR
        if (lv_obj_check_type(obj, &lv_bar_class)) {
            node->has_value = true;
            node->value = lv_bar_get_value(obj);
        } else
#endif
#if LV_USE_ARC
            if (lv_obj_check_type(obj, &lv_arc_class)) {
                node->has_value = true;
                node->value = lv_arc_get_value(obj);
            } else
#endif
#if LV_USE_SPINBOX
                if (lv_obj_check_type(obj, &lv_spinbox_class)) {
                    node->has_value = true;
                    node->value = lv_spinbox_get_value(obj);
                } else
#endif
#if LV_USE_DROPDOWN
                    if (lv_obj_check_type(obj, &lv_dropdown_class)) {
                        node->has_value = true;
                        node->value = (int32_t)lv_dropdown_get_selected(obj) + 1;
                    } else
#endif
#if LV_USE_ROLLER
                        if (lv_obj_check_type(obj, &lv_roller_class)) {
                            node->has_value = true;
                            node->value = (int32_t)lv_roller_get_selected(obj) + 1;
                        } else
#endif
                        {
                            (void)0;
                        }
    uint32_t children = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < children; ++i) {
        if (tree->count == tree->capacity) {
            tree->truncated = true;
            break;
        }
        diagnostic_visit(lv, tree, lv_obj_get_child(obj, (int32_t)i), index + 1, depth + 1);
    }
}

static int diagnostic_inspect(lua_State *L)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    static const char *const inspect_fields[] = {"max_nodes", NULL};

    lua_lvgl_check_opt_fields(L, 1, "inspect", LUA_LVGL_OPT_FIELDS(inspect_fields));
    size_t maximum = diagnostic_option(L, 1, "max_nodes", 64, UI_NODE_MAX);
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    if (claw_lua_buffer_resize(buffer, maximum * sizeof(ui_node_t)) != ESP_OK) {
        return claw_lua_module_error(L, "no_memory", "UI inspection allocation budget exceeded");
    }
    memset(claw_lua_buffer_data(buffer), 0, maximum * sizeof(ui_node_t));
    ui_tree_t tree = {.nodes = claw_lua_buffer_data(buffer), .capacity = maximum};
    esp_err_t err = diagnostic_lock(L);
    if (err != ESP_OK) {
        return diagnostic_error(L, err);
    }
    lv_obj_t *screen = lv_display_get_screen_active(lv->display);
    lv_obj_update_layout(screen);
    diagnostic_visit(lv, &tree, screen, 0, 0);
    // Only walk the session-owned top overlay, never display_service's internal blockers on lv_layer_top().
    if (lv->top_layer && lv_obj_is_valid(lv->top_layer)) {
        lv_obj_update_layout(lv->top_layer);
        diagnostic_visit(lv, &tree, lv->top_layer, 0, 0);
    }
    lua_lvgl_unlock(L);
    lua_createtable(L, 0, 2);
    int result = lua_gettop(L);
    lua_pushboolean(L, tree.truncated); lua_setfield(L, result, "truncated");
    claw_lua_json_new_array(L);
    for (size_t i = 0; i < tree.count; ++i) {
        const ui_node_t *node = &tree.nodes[i];
        lua_createtable(L, 0, 14);
#define UI_INTEGER(name, value) do { lua_pushinteger(L, (value)); lua_setfield(L, -2, (name)); } while (0)
#define UI_BOOLEAN(name, value) do { lua_pushboolean(L, (value)); lua_setfield(L, -2, (name)); } while (0)
#define UI_STRING(name, value) do { lua_pushstring(L, (value)); lua_setfield(L, -2, (name)); } while (0)
        UI_INTEGER("node_id", i + 1); UI_INTEGER("parent_id", node->parent);
        UI_INTEGER("x", node->x); UI_INTEGER("y", node->y); UI_INTEGER("width", node->width); UI_INTEGER("height", node->height);
        UI_BOOLEAN("hidden", node->hidden); UI_BOOLEAN("disabled", node->disabled); UI_BOOLEAN("checked", node->checked);
        UI_BOOLEAN("text_truncated", node->text_truncated);
        UI_STRING("type", node->type); UI_STRING("text", node->text);
        if (node->has_value) {
            UI_INTEGER("value", node->value);
        }
        if (node->target[0]) {
            UI_STRING("target", node->target);
        }
#undef UI_INTEGER
#undef UI_BOOLEAN
#undef UI_STRING
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, result, "nodes");
    claw_lua_buffer_release(buffer);
    lua_pushvalue(L, result);
    return 1;
}

static int diagnostic_status(lua_State *L)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    char job_id[CLAW_LUA_JOB_ID_SIZE] = {0};
    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return diagnostic_error(L, err);
    }
    bool initialized = lv->runtime_initialized;
    int width = lv->width, height = lv->height;
    if (initialized) {
        memcpy(job_id, lv->job_id, sizeof(job_id));
    }
    lua_lvgl_unlock(L);
    lua_createtable(L, 0, 5);
    lua_pushboolean(L, initialized); lua_setfield(L, -2, "initialized");
    lua_pushstring(L, job_id); lua_setfield(L, -2, "owner_job_id");
    lua_pushinteger(L, width); lua_setfield(L, -2, "width");
    lua_pushinteger(L, height); lua_setfield(L, -2, "height");
    lua_pushboolean(L, LV_USE_SNAPSHOT); lua_setfield(L, -2, "snapshot_supported");
    return 1;
}

#if LV_USE_SNAPSHOT
static void diagnostic_free_screenshot(void *ctx, const uint8_t *data)
{
    (void)ctx;
    heap_caps_free((void *)data);
}

// Renders the active screen into a buffer that the returned image.frame then owns.
static int diagnostic_screenshot(lua_State *L)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = diagnostic_lock(L);
    if (err != ESP_OK) {
        return diagnostic_error(L, err);
    }
    int width = lv->width, height = lv->height;
    uint32_t generation = lv->generation;
    lua_lvgl_unlock(L);
    if (width <= 0 || height <= 0 || (size_t)width * (size_t)height > LUA_IMAGE_MAX_PIXELS) {
        return claw_lua_module_error(L, "too_large", "screen dimensions exceed image limits");
    }
    uint32_t stride = lv_draw_buf_width_to_stride((uint32_t)width, LV_COLOR_FORMAT_RGB888);
    size_t row_bytes = (size_t)width * SCREENSHOT_BGR888_BYTES, bytes = (size_t)stride * (size_t)height;
    // Reserve the userdata first so no Lua allocation can fail while the native buffer is unowned.
    lua_image_frame_handle_t frame = lua_image_prepare_frame(L);
    uint8_t *pixels = claw_lua_alloc_native(L, bytes, LV_DRAW_BUF_ALIGN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pixels == NULL) {
        return claw_lua_module_error(L, "no_memory", "screenshot buffer allocation failed");
    }
    lv_draw_buf_t draw;
    if (lv_draw_buf_init(&draw, width, height, LV_COLOR_FORMAT_RGB888, stride, pixels, (uint32_t)bytes) != LV_RESULT_OK) {
        heap_caps_free(pixels);
        return claw_lua_module_error(L, "capture_failed", "cannot initialize snapshot buffer");
    }
    err = diagnostic_lock(L);
    if (err != ESP_OK) {
        heap_caps_free(pixels);
        return diagnostic_error(L, err);
    }
    lv_result_t captured = LV_RESULT_INVALID;
    if (lv->generation == generation) {
        captured = lv_snapshot_take_to_draw_buf(lv_display_get_screen_active(lv->display), LV_COLOR_FORMAT_RGB888, &draw);
    }
    int64_t captured_us = esp_timer_get_time();
    lua_lvgl_unlock(L);
    if (claw_lua_runtime_stop_requested(L) || captured != LV_RESULT_OK) {
        heap_caps_free(pixels);
        pixels = NULL;
        claw_lua_runtime_check_interrupt(L);
        return captured == LV_RESULT_OK ? diagnostic_error(L, ESP_ERR_NOT_FINISHED) :
               claw_lua_module_error(L, "capture_failed", "screen changed or snapshot renderer failed");
    }
    // image.frame rows are packed; the renderer may pad each row to its stride.
    for (int row = 1; stride != row_bytes && row < height; ++row) {
        memmove(pixels + (size_t)row * row_bytes, pixels + (size_t)row * stride, row_bytes);
    }
    const lua_image_frame_info_t info = {
        .width = width, .height = height, .timestamp_us = captured_us, .pixel_format = LUA_IMAGE_FOURCC_BGR888,
    };
    err = lua_image_adopt_frame(frame, pixels, row_bytes * (size_t)height, &info, diagnostic_free_screenshot, NULL);
    if (err != ESP_OK) {
        heap_caps_free(pixels);
        return claw_lua_module_error(L, err == ESP_ERR_NO_MEM ? "no_memory" : "capture_failed", esp_err_to_name(err));
    }
    return 1;
}
#else
static int diagnostic_screenshot(lua_State *L)
{
    return claw_lua_module_error(L, "not_supported", "LVGL snapshot support is disabled in this firmware");
}
#endif

static int diagnostic_dispatch_event(lua_State *L)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    static const char *const dispatch_event_fields[] = {"target", "event", "value", "text", NULL};

    luaL_checktype(L, 1, LUA_TTABLE);
    lua_lvgl_check_opt_fields(L, 1, "dispatch_event", LUA_LVGL_OPT_FIELDS(dispatch_event_fields));
    lua_getfield(L, 1, "target");
    size_t length;
    const char *target = luaL_checklstring(L, -1, &length);
    luaL_argcheck(L, length == 17 && strlen(target) == length, 1, "target must come from lvgl.inspect");
    lua_getfield(L, 1, "event");
    const char *event = luaL_checkstring(L, -1);
    lv_event_code_t code;
    if (!strcmp(event, "clicked")) {
        code = LV_EVENT_CLICKED;
    } else if (!strcmp(event, "pressed")) {
        code = LV_EVENT_PRESSED;
    } else if (!strcmp(event, "released")) {
        code = LV_EVENT_RELEASED;
    } else if (!strcmp(event, "value_changed")) {
        code = LV_EVENT_VALUE_CHANGED;
    } else if (!strcmp(event, "ready")) {
        code = LV_EVENT_READY;
    } else if (!strcmp(event, "cancel")) {
        code = LV_EVENT_CANCEL;
    } else {
        return claw_lua_module_error(L, "invalid_args",
                                     "test event must be clicked, pressed, released, value_changed, ready or cancel");
    }

    bool has_value = false, value_is_bool = false, bool_val = false;
    lua_Integer int_val = 0;
    lua_getfield(L, 1, "value");
    if (!lua_isnil(L, -1)) {
        has_value = true;
        if (lua_isboolean(L, -1)) {
            value_is_bool = true;
            bool_val = lua_toboolean(L, -1) != 0;
        } else if (lua_isinteger(L, -1)) {
            int_val = lua_tointeger(L, -1);
        } else {
            lua_pop(L, 1);
            return claw_lua_module_error(L, "invalid_args", "value must be an integer or boolean");
        }
    }
    lua_pop(L, 1);

    bool has_text = false;
    const char *text_val = NULL;
    lua_getfield(L, 1, "text");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TSTRING) {
            lua_pop(L, 1);
            return claw_lua_module_error(L, "invalid_args", "text must be a string");
        }
        has_text = true;
        text_val = lua_tostring(L, -1);
    }
    // Keep text string anchored on the Lua stack until lv_textarea_set_text completes.

    // Allocate the receipt before injecting an event; failure must not invite replay.
    lua_createtable(L, 0, 2);
    lua_pushliteral(L, "accepted"); lua_setfield(L, -2, "status");
    lua_pushboolean(L, true); lua_setfield(L, -2, "synthetic");
    int result = lua_gettop(L);
    esp_err_t err = diagnostic_lock(L);
    if (err != ESP_OK) {
        return diagnostic_error(L, err);
    }
    lv_obj_t *obj = NULL;
    lua_lvgl_obj_type_t obj_type = LUA_LVGL_OBJ_GENERIC;
    for (lua_lvgl_obj_record_t *record = lv->records; record; record = record->next) {
        char candidate[18]; diagnostic_target(candidate, sizeof(candidate), record);
        if (record->valid && record->generation == lv->generation && !strcmp(candidate, target)) {
            obj = record->obj;
            obj_type = record->type;
            break;
        }
    }
    lv_obj_t *obj_scr = obj ? lv_obj_get_screen(obj) : NULL;
    bool on_visible_layer = obj_scr == lv_display_get_screen_active(lv->display) ||
                            obj_scr == lv_display_get_layer_top(lv->display);
    bool enabled = obj && on_visible_layer && !lv_obj_has_state(obj, LV_STATE_DISABLED) && lv_obj_is_visible(obj);
    if (!enabled) {
        lua_lvgl_unlock(L);
        return claw_lua_module_error(L, "not_found", "target is stale, hidden, disabled or deleted");
    }

    const char *apply_err = NULL;
    if (has_value) {
        switch (obj_type) {
        case LUA_LVGL_OBJ_BAR:
            if (value_is_bool) {
                apply_err = "bar value must be an integer";
            } else {
                lv_bar_set_value(obj, (int32_t)int_val, LV_ANIM_OFF);
            }
            break;
        case LUA_LVGL_OBJ_SLIDER:
            if (value_is_bool) {
                apply_err = "slider value must be an integer";
            } else {
                lv_slider_set_value(obj, (int32_t)int_val, LV_ANIM_OFF);
            }
            break;
        case LUA_LVGL_OBJ_ARC:
            if (value_is_bool) {
                apply_err = "arc value must be an integer";
            } else {
                lv_arc_set_value(obj, (int32_t)int_val);
            }
            break;
        case LUA_LVGL_OBJ_SWITCH:
        case LUA_LVGL_OBJ_CHECKBOX:
            if (!value_is_bool) {
                apply_err = "switch/checkbox value must be a boolean";
            } else if (bool_val) {
                lv_obj_add_state(obj, LV_STATE_CHECKED);
            } else {
                lv_obj_remove_state(obj, LV_STATE_CHECKED);
            }
            break;
        case LUA_LVGL_OBJ_DROPDOWN:
            if (value_is_bool || int_val < 1 || (uint32_t)(int_val - 1) >= lv_dropdown_get_option_count(obj)) {
                apply_err = "dropdown value out of range";
            } else {
                lv_dropdown_set_selected(obj, (uint32_t)(int_val - 1));
            }
            break;
        case LUA_LVGL_OBJ_ROLLER:
            if (value_is_bool || int_val < 1 || (uint32_t)(int_val - 1) >= lv_roller_get_option_count(obj)) {
                apply_err = "roller value out of range";
            } else {
                lv_roller_set_selected(obj, (uint32_t)(int_val - 1), LV_ANIM_OFF);
            }
            break;
        default:
            apply_err = "value is not supported for this widget type";
            break;
        }
    }
    if (!apply_err && has_text) {
        if (obj_type != LUA_LVGL_OBJ_TEXTAREA) {
            apply_err = "text is only supported for textarea widgets";
        } else {
            lv_textarea_set_text(obj, text_val);
        }
    }
    if (apply_err) {
        lua_lvgl_unlock(L);
        return claw_lua_module_error(L, "invalid_args", apply_err);
    }

    // LVGL pressed/released parameters are input-device pointers, never a marker.
    bool previous_synthetic = lv->synthetic_dispatch;
    lv->synthetic_dispatch = true;
    lv_result_t sent = lv_obj_send_event(obj, code, NULL);
    lv->synthetic_dispatch = previous_synthetic;
    lua_lvgl_unlock(L);
    if (sent != LV_RESULT_OK) {
        return claw_lua_module_error(L, "event_failed", "event dispatch ended without confirmation; do not replay automatically");
    }
    claw_lua_runtime_log(L, "lvgl.dispatch_event", "synthetic event accepted; callback runs on UI job");
    lua_pushvalue(L, result);
    return 1;
}

const luaL_Reg lua_lvgl_diagnostic_funcs[] = {
    {"status", diagnostic_status}, {"inspect", diagnostic_inspect}, {"screenshot", diagnostic_screenshot},
    {"dispatch_event", diagnostic_dispatch_event}, {NULL, NULL},
};
