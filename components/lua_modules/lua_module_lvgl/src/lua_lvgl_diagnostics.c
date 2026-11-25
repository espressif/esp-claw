/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Snapshot native state under the UI locks; allocate/encode Lua values after unlocking.
#include "lua_lvgl_private.h"
#include <inttypes.h>
#include "claw_lua_value.h"
#include "lua_image.h"

#define UI_NODE_MAX 256
#define UI_DEPTH_MAX 16
#define UI_TEXT_MAX 160

bool lua_lvgl_event_is_synthetic(lv_event_t *event)
{
    (void)event;
    return s_lvgl.synthetic_dispatch;
}

typedef struct {
    uint32_t parent;
    int32_t x, y, width, height;
    bool hidden, disabled, checked, text_truncated;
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
        return claw_lua_module_error(L, "cancelled", "UI diagnostic deadline or cancellation requested");
    }
    return claw_lua_module_error(L, err == ESP_ERR_NOT_ALLOWED ? "forbidden" : err == ESP_ERR_TIMEOUT ? "busy" : "not_available",
                                 err == ESP_ERR_NOT_ALLOWED ? "UI job belongs to another session or runtime" : "no accessible active Lua LVGL session");
}

// Caller unlocks only on success. No Lua allocation while locks are held.
static esp_err_t diagnostic_lock(lua_State *L)
{
    if (claw_lua_ipc_background(L)) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        return ESP_ERR_NOT_FINISHED;
    }
    esp_err_t err = lua_lvgl_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (!s_lvgl.runtime_initialized || !s_lvgl.display || !display_service_session_is_active(s_lvgl.display_session)) {
        err = ESP_ERR_INVALID_STATE;
    } else if (s_lvgl.runtime != claw_lua_runtime_from_state(L) || !claw_lua_runtime_job_access(L, s_lvgl.job_id)) {
        err = ESP_ERR_NOT_ALLOWED;
    }
    if (err != ESP_OK) {
        lua_lvgl_unlock();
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

static void diagnostic_visit(ui_tree_t *tree, lv_obj_t *obj, uint32_t parent, unsigned depth)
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
    for (lua_lvgl_obj_record_t *record = s_lvgl.records; record; record = record->next) {
        if (record->valid && record->obj == obj && record->generation == s_lvgl.generation) {
            diagnostic_target(node->target, sizeof(node->target), record);
            const char *type = lua_lvgl_metatable_for_type(record->type);
            strlcpy(node->type, type + strlen("lvgl.obj."), sizeof(node->type));
            break;
        }
    }
    if (lv_obj_check_type(obj, &lv_label_class)) {
        const char *text = lv_label_get_text(obj);
        size_t length = strlen(text);
        node->text_truncated = length >= sizeof(node->text);
        // Keep the copied prefix valid UTF-8 when the byte budget cuts a character.
        size_t copied = length < sizeof(node->text) ? length : sizeof(node->text) - 1;
        if (copied < length) {
            while (copied && (((unsigned char)text[copied] & 0xc0) == 0x80)) {
                --copied;
            }
        }
        memcpy(node->text, text, copied); node->text[copied] = 0;
    }
    uint32_t children = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < children; ++i) {
        if (tree->count == tree->capacity) {
            tree->truncated = true;
            break;
        }
        diagnostic_visit(tree, lv_obj_get_child(obj, (int32_t)i), index + 1, depth + 1);
    }
}

static int diagnostic_inspect(lua_State *L)
{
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
    lv_obj_t *screen = lv_display_get_screen_active(s_lvgl.display);
    lv_obj_update_layout(screen);
    diagnostic_visit(&tree, screen, 0, 0);
    lua_lvgl_unlock();
    lua_createtable(L, 0, 2);
    int result = lua_gettop(L);
    lua_pushboolean(L, tree.truncated); lua_setfield(L, result, "truncated");
    claw_lua_json_new_array(L);
    for (size_t i = 0; i < tree.count; ++i) {
        const ui_node_t *node = &tree.nodes[i];
        lua_createtable(L, 0, 13);
#define UI_INTEGER(name, value) do { lua_pushinteger(L, (value)); lua_setfield(L, -2, (name)); } while (0)
#define UI_BOOLEAN(name, value) do { lua_pushboolean(L, (value)); lua_setfield(L, -2, (name)); } while (0)
#define UI_STRING(name, value) do { lua_pushstring(L, (value)); lua_setfield(L, -2, (name)); } while (0)
        UI_INTEGER("node_id", i + 1); UI_INTEGER("parent_id", node->parent);
        UI_INTEGER("x", node->x); UI_INTEGER("y", node->y); UI_INTEGER("width", node->width); UI_INTEGER("height", node->height);
        UI_BOOLEAN("hidden", node->hidden); UI_BOOLEAN("disabled", node->disabled); UI_BOOLEAN("checked", node->checked);
        UI_BOOLEAN("text_truncated", node->text_truncated);
        UI_STRING("type", node->type); UI_STRING("text", node->text);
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
    char job_id[CLAW_LUA_JOB_ID_SIZE] = {0};
    esp_err_t err = lua_lvgl_lock();
    if (err != ESP_OK) {
        return diagnostic_error(L, err);
    }
    bool initialized = s_lvgl.runtime_initialized;
    int width = s_lvgl.width, height = s_lvgl.height;
    if (initialized) {
        memcpy(job_id, s_lvgl.job_id, sizeof(job_id));
    }
    lua_lvgl_unlock();
    lua_createtable(L, 0, 5);
    lua_pushboolean(L, initialized); lua_setfield(L, -2, "initialized");
    lua_pushstring(L, job_id); lua_setfield(L, -2, "owner_job_id");
    lua_pushinteger(L, width); lua_setfield(L, -2, "width");
    lua_pushinteger(L, height); lua_setfield(L, -2, "height");
    lua_pushboolean(L, LV_USE_SNAPSHOT); lua_setfield(L, -2, "snapshot_supported");
    return 1;
}

static int diagnostic_screenshot(lua_State *L)
{
    size_t path_length;
    const char *path = luaL_checklstring(L, 1, &path_length);
    luaL_argcheck(L, strlen(path) == path_length, 1, "path contains NUL");
    size_t maximum = diagnostic_option(L, 2, "max_bytes", LUA_IMAGE_SNAPSHOT_MAX_BYTES, LUA_IMAGE_SNAPSHOT_MAX_BYTES);
#if LV_USE_SNAPSHOT
    esp_err_t err = diagnostic_lock(L);
    if (err != ESP_OK) {
        return diagnostic_error(L, err);
    }
    int width = s_lvgl.width, height = s_lvgl.height;
    uint32_t generation = s_lvgl.generation;
    lua_lvgl_unlock();
    if (width <= 0 || height <= 0 || width > LUA_IMAGE_SNAPSHOT_MAX_DIMENSION || height > LUA_IMAGE_SNAPSHOT_MAX_DIMENSION) {
        return claw_lua_module_error(L, "too_large", "screen dimensions exceed capture limits");
    }
    uint32_t stride = lv_draw_buf_width_to_stride((uint32_t)width, LV_COLOR_FORMAT_RGB888);
    uint64_t bytes = (uint64_t)stride * (uint32_t)height + LV_DRAW_BUF_ALIGN;
    if (bytes > maximum) {
        return claw_lua_module_error(L, "too_large", "snapshot buffer exceeds max_bytes");
    }
    // Root both allocations before acquiring the locks; OOM cannot strand the UI lock.
    lv_draw_buf_t *draw = lua_newuserdata(L, sizeof(*draw));
    claw_lua_buffer_handle_t pixels = claw_lua_buffer_new(L);
    if (claw_lua_buffer_resize(pixels, (size_t)bytes) != ESP_OK) {
        return claw_lua_module_error(L, "no_memory", "snapshot allocation budget exceeded");
    }
    if (lv_draw_buf_init(draw, width, height, LV_COLOR_FORMAT_RGB888, stride, claw_lua_buffer_data(pixels), (uint32_t)bytes) != LV_RESULT_OK) {
        return claw_lua_module_error(L, "capture_failed", "cannot initialize snapshot buffer");
    }
    err = diagnostic_lock(L);
    if (err != ESP_OK) {
        return diagnostic_error(L, err);
    }
    lv_result_t captured = LV_RESULT_INVALID;
    if (s_lvgl.generation == generation) {
        captured = lv_snapshot_take_to_draw_buf(lv_display_get_screen_active(s_lvgl.display), LV_COLOR_FORMAT_RGB888, draw);
    }
    int64_t captured_us = esp_timer_get_time();
    lua_lvgl_unlock();
    if (claw_lua_runtime_stop_requested(L)) {
        return diagnostic_error(L, ESP_ERR_NOT_FINISHED);
    }
    if (captured != LV_RESULT_OK) {
        return claw_lua_module_error(L, "capture_failed", "screen changed or snapshot renderer failed");
    }
    int count = lua_image_write_snapshot(L, path, draw->data, draw->header.w, draw->header.h, draw->header.stride,
                                         LUA_IMAGE_FORMAT_BGR888, maximum, captured_us);
    claw_lua_buffer_release(pixels);
    return count;
#else
    (void)path; (void)maximum;
    return claw_lua_module_error(L, "not_supported", "LVGL snapshot support is disabled in this firmware");
#endif
}

static int diagnostic_test_event(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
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
    } else {
        return claw_lua_module_error(L, "invalid_args", "test event must be clicked, pressed or released");
    }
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
    for (lua_lvgl_obj_record_t *record = s_lvgl.records; record; record = record->next) {
        char candidate[18]; diagnostic_target(candidate, sizeof(candidate), record);
        if (record->valid && record->generation == s_lvgl.generation && !strcmp(candidate, target)) {
            obj = record->obj;
            break;
        }
    }
    bool enabled = obj && lv_obj_is_valid(obj) && lv_obj_get_screen(obj) == lv_display_get_screen_active(s_lvgl.display) &&
                   !lv_obj_has_state(obj, LV_STATE_DISABLED) && lv_obj_is_visible(obj);
    // LVGL pressed/released parameters are input-device pointers, never a marker.
    bool previous_synthetic = s_lvgl.synthetic_dispatch;
    s_lvgl.synthetic_dispatch = true;
    lv_result_t sent = enabled ? lv_obj_send_event(obj, code, NULL) : LV_RESULT_INVALID;
    s_lvgl.synthetic_dispatch = previous_synthetic;
    lua_lvgl_unlock();
    if (!enabled) {
        return claw_lua_module_error(L, "not_found", "target is stale, hidden, disabled or deleted");
    }
    if (sent != LV_RESULT_OK) {
        return claw_lua_module_error(L, "event_failed", "event dispatch ended without confirmation; do not replay automatically");
    }
    claw_lua_runtime_log(L, "lvgl.test_event", "synthetic event accepted; callback runs on UI job");
    lua_pushvalue(L, result);
    return 1;
}

const luaL_Reg lua_lvgl_diagnostic_funcs[] = {
    {"status", diagnostic_status}, {"inspect", diagnostic_inspect}, {"screenshot", diagnostic_screenshot},
    {"test_event", diagnostic_test_event}, {NULL, NULL},
};
