/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lua_module.h"
#ifndef __EMSCRIPTEN__
#include "claw_lua_wait.h"
#endif
#include "lua_lvgl_private.h"

#ifdef __EMSCRIPTEN__
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

#define LUA_LVGL_EVENTS_MT "lvgl.events"

static const char *TAG = "lua_lvgl_evt";

static void lua_lvgl_require_event_owner(lua_State *L)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_state_lock(lv);
    if (err != ESP_OK) {
        lua_lvgl_error_esp(L, "lock", err);
    }
    bool owner = lv->runtime_initialized && lv->runtime_owner == L;
    lua_lvgl_state_unlock(lv);
    if (!owner) {
        luaL_error(L, "LVGL event callbacks must run on the owning UI job");
    }
}

typedef struct {
    const char *name;
    lv_event_code_t code;
} lua_lvgl_event_name_t;

static const lua_lvgl_event_name_t s_event_names[] = {
    {"clicked",             LV_EVENT_CLICKED},
    {"short_clicked",       LV_EVENT_SHORT_CLICKED},
    {"pressed",             LV_EVENT_PRESSED},
    {"pressing",            LV_EVENT_PRESSING},
    {"press_lost",          LV_EVENT_PRESS_LOST},
    {"released",            LV_EVENT_RELEASED},
    {"long_pressed",        LV_EVENT_LONG_PRESSED},
    {"long_pressed_repeat", LV_EVENT_LONG_PRESSED_REPEAT},
    {"value_changed",       LV_EVENT_VALUE_CHANGED},
    {"focused",             LV_EVENT_FOCUSED},
    {"defocused",           LV_EVENT_DEFOCUSED},
    {"ready",               LV_EVENT_READY},
    {"cancel",              LV_EVENT_CANCEL},
    {"scroll_begin",        LV_EVENT_SCROLL_BEGIN},
    {"scroll",              LV_EVENT_SCROLL},
    {"scroll_end",          LV_EVENT_SCROLL_END},
    {"gesture",             LV_EVENT_GESTURE},
};

#define LUA_LVGL_EVENT_NAME_COUNT \
    (sizeof(s_event_names) / sizeof(s_event_names[0]))

bool lua_lvgl_event_code_for_name(const char *name, lv_event_code_t *out, const char **out_canonical)
{
    if (!name || !out) {
        return false;
    }
    for (size_t i = 0; i < LUA_LVGL_EVENT_NAME_COUNT; i++) {
        if (strcmp(name, s_event_names[i].name) == 0) {
            *out = s_event_names[i].code;
            if (out_canonical) {
                *out_canonical = s_event_names[i].name;
            }
            return true;
        }
    }
    return false;
}

bool lua_lvgl_is_pointer_event(lv_event_code_t code)
{
    switch (code) {
    case LV_EVENT_CLICKED:
    case LV_EVENT_SHORT_CLICKED:
    case LV_EVENT_PRESSED:
    case LV_EVENT_PRESSING:
    case LV_EVENT_PRESS_LOST:
    case LV_EVENT_RELEASED:
    case LV_EVENT_LONG_PRESSED:
    case LV_EVENT_LONG_PRESSED_REPEAT:
        return true;
    default:
        return false;
    }
}

static const char *gesture_dir_name(lv_dir_t dir)
{
    switch (dir) {
    case LV_DIR_LEFT: return "left";
    case LV_DIR_RIGHT: return "right";
    case LV_DIR_TOP: return "top";
    case LV_DIR_BOTTOM: return "bottom";
    default: return "none";
    }
}

void lua_lvgl_queue_pending_unref_locked(lua_lvgl_state_t *lv, int ref)
{
    lua_lvgl_pending_unref_t *node;

    if (ref == LUA_NOREF || ref == LUA_REFNIL) {
        return;
    }
    node = (lua_lvgl_pending_unref_t *)calloc(1, sizeof(*node));
    if (!node) {
        ESP_LOGE(TAG, "pending_unref alloc failed; leaking registry ref %d", ref);
        return;
    }
    node->ref = ref;
    node->next = lv->pending_unrefs;
    lv->pending_unrefs = node;
}

lua_lvgl_pending_unref_t *lua_lvgl_take_pending_unrefs_locked(lua_lvgl_state_t *lv)
{
    lua_lvgl_pending_unref_t *list = lv->pending_unrefs;
    lv->pending_unrefs = NULL;
    return list;
}

void lua_lvgl_unref_pending_list(lua_State *L, lua_lvgl_pending_unref_t *list)
{
    while (list) {
        lua_lvgl_pending_unref_t *next = list->next;

        if (L && list->ref != LUA_NOREF && list->ref != LUA_REFNIL) {
            luaL_unref(L, LUA_REGISTRYINDEX, list->ref);
        }
        free(list);
        list = next;
    }
}

void lua_lvgl_drain_pending_unrefs_locked(lua_lvgl_state_t *lv, lua_State *L)
{
    lua_lvgl_unref_pending_list(L, lua_lvgl_take_pending_unrefs_locked(lv));
}

static void lua_lvgl_enqueue_sub_locked(lua_lvgl_state_t *lv, lua_lvgl_event_sub_t *sub)
{
    sub->queued = true;
    sub->queued_us = esp_timer_get_time();
    sub->queue_next = NULL;
    if (lv->event_queue_tail) {
        lv->event_queue_tail->queue_next = sub;
    } else {
        lv->event_queue_head = sub;
    }
    lv->event_queue_tail = sub;
    atomic_store(&lv->has_events, true);
    claw_lua_ipc_signal(lv->ipc_owner, CLAW_IPC_LVGL);
}

static lua_lvgl_event_sub_t *lua_lvgl_dequeue_sub_locked(lua_lvgl_state_t *lv)
{
    lua_lvgl_event_sub_t *head = lv->event_queue_head;

    if (!head) {
        return NULL;
    }
    lv->event_queue_head = head->queue_next;
    head->dispatched_queued_us = head->queued_us;
    if (!lv->event_queue_head) {
        lv->event_queue_tail = NULL;
        atomic_store(&lv->has_events, false);
        claw_lua_ipc_clear_signal(lv->ipc_owner, CLAW_IPC_LVGL);
    }
    head->queue_next = NULL;
    head->queued = false;
    head->dispatched_synthetic = head->synthetic;
    head->synthetic = false;
    head->dispatched_has_point = head->has_point;
    head->dispatched_pt_x = head->pt_x;
    head->dispatched_pt_y = head->pt_y;
    head->has_point = false;
    head->dispatched_gesture_dir = head->gesture_dir;
    head->gesture_dir = LV_DIR_NONE;
    return head;
}

void lua_lvgl_queue_oneshot_callback_locked(lua_lvgl_state_t *lv, int callback_ref, const char *event_name)
{
    lua_lvgl_event_sub_t *sub;

    if (!lv || callback_ref == LUA_NOREF) {
        return;
    }
    sub = (lua_lvgl_event_sub_t *)calloc(1, sizeof(*sub));
    if (!sub) {
        lua_lvgl_queue_pending_unref_locked(lv, callback_ref);
        return;
    }
    sub->callback_ref = callback_ref;
    sub->event_name = event_name;
    sub->oneshot = true;
    lua_lvgl_enqueue_sub_locked(lv, sub);
}

static void lua_lvgl_event_trampoline(lv_event_t *e)
{
    lua_lvgl_event_sub_t *sub = (lua_lvgl_event_sub_t *)lv_event_get_user_data(e);

    if (!sub || sub->dead || !sub->record || sub->callback_ref == LUA_NOREF) {
        return;
    }
    lua_lvgl_state_t *lv = sub->record->state;
    bool synthetic = lua_lvgl_event_is_synthetic(lv, e);
    sub->synthetic |= synthetic;

    if (!synthetic) {
        lv_indev_t *indev = lv_indev_active();
        if (indev && lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_point_t pt = {0, 0};
            lv_indev_get_point(indev, &pt);
            sub->has_point = true;
            sub->pt_x = pt.x;
            sub->pt_y = pt.y;
        }
        if (sub->code == LV_EVENT_GESTURE && indev) {
            sub->gesture_dir = lv_indev_get_gesture_dir(indev);
        }
    }

    if (sub->queued) {
        return;
    }
    lua_lvgl_enqueue_sub_locked(lv, sub);
}

static void lua_lvgl_destroy_unqueued_sub_locked(lua_lvgl_state_t *lv, lua_lvgl_event_sub_t *sub)
{
    if (!sub) {
        return;
    }
    lua_lvgl_queue_pending_unref_locked(lv, sub->callback_ref);
    sub->callback_ref = LUA_NOREF;
    free(sub);
}

static void lua_lvgl_detach_sub_locked(lua_lvgl_obj_record_t *record,
                                       lua_lvgl_event_sub_t *sub)
{
    lua_lvgl_event_sub_t **link;

    if (!record || !sub) {
        return;
    }
    for (link = &record->events; *link != NULL; link = &(*link)->next) {
        if (*link == sub) {
            *link = sub->next;
            break;
        }
    }
    sub->next = NULL;
    sub->record = NULL;
    if (sub->queued) {
        sub->dead = true;
    } else {
        lua_lvgl_destroy_unqueued_sub_locked(record->state, sub);
    }
}

void lua_lvgl_record_release_events_locked(lua_lvgl_obj_record_t *record)
{
    lua_lvgl_event_sub_t *sub;

    if (!record) {
        return;
    }
    sub = record->events;
    record->events = NULL;
    while (sub) {
        lua_lvgl_event_sub_t *next = sub->next;

        if (record->valid && record->obj) {
            lv_obj_remove_event_cb_with_user_data(record->obj, lua_lvgl_event_trampoline, sub);
        }
        sub->next = NULL;
        sub->record = NULL;
        if (sub->queued) {
            sub->dead = true;
        } else {
            lua_lvgl_destroy_unqueued_sub_locked(record->state, sub);
        }
        sub = next;
    }
}

bool lua_lvgl_parse_event_bindings_safe(lua_State *L, int index, lua_lvgl_event_binding_t **out_bindings,
                                        char *err, size_t err_sz)
{
    lua_lvgl_event_binding_t *head = NULL;
    lua_lvgl_event_binding_t *tail = NULL;

    *out_bindings = NULL;
    index = lua_absindex(L, index);
    if (!lua_istable(L, index)) {
        snprintf(err, err_sz, "lvgl 'on' option must be a table");
        return false;
    }
    lua_pushnil(L);
    while (lua_next(L, index)) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            lua_pop(L, 2);
            lua_lvgl_free_event_bindings(L, head);
            snprintf(err, err_sz, "lvgl 'on' keys must be event names");
            return false;
        }
        const char *name = lua_tostring(L, -2);
        lv_event_code_t code;
        const char *canonical = NULL;
        if (!lua_lvgl_event_code_for_name(name, &code, &canonical)) {
            lua_pop(L, 2);
            lua_lvgl_free_event_bindings(L, head);
            snprintf(err, err_sz, "lvgl unknown event name: %s", name);
            return false;
        }
        if (!lua_isfunction(L, -1)) {
            lua_pop(L, 2);
            lua_lvgl_free_event_bindings(L, head);
            snprintf(err, err_sz, "lvgl event handler for '%s' must be a function", name);
            return false;
        }
        lua_lvgl_event_binding_t *node = (lua_lvgl_event_binding_t *)calloc(1, sizeof(*node));
        if (!node) {
            lua_pop(L, 2);
            lua_lvgl_free_event_bindings(L, head);
            snprintf(err, err_sz, "lvgl event binding allocation failed");
            return false;
        }
        node->code = code;
        node->event_name = canonical;
        node->callback_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        if (tail) {
            tail->next = node;
        } else {
            head = node;
        }
        tail = node;
    }
    *out_bindings = head;
    return true;
}

void lua_lvgl_free_event_bindings(lua_State *L, lua_lvgl_event_binding_t *bindings)
{
    while (bindings) {
        lua_lvgl_event_binding_t *next = bindings->next;
        if (L && bindings->callback_ref != LUA_NOREF && bindings->callback_ref != LUA_REFNIL) {
            luaL_unref(L, LUA_REGISTRYINDEX, bindings->callback_ref);
        }
        free(bindings);
        bindings = next;
    }
}

void lua_lvgl_attach_event_bindings_locked(lua_lvgl_obj_record_t *record, lua_lvgl_event_binding_t *bindings)
{
    while (bindings) {
        lua_lvgl_event_binding_t *next = bindings->next;
        lua_lvgl_event_sub_t *sub = (lua_lvgl_event_sub_t *)calloc(1, sizeof(*sub));
        if (!sub) {
            lua_lvgl_queue_pending_unref_locked(record->state, bindings->callback_ref);
            free(bindings);
            bindings = next;
            continue;
        }
        sub->callback_ref = bindings->callback_ref;
        sub->code = bindings->code;
        sub->event_name = bindings->event_name;
        sub->record = record;
        sub->next = record->events;
        record->events = sub;
        lv_obj_add_event_cb(record->obj, lua_lvgl_event_trampoline, sub->code, sub);
        free(bindings);
        bindings = next;
    }
}

int lua_lvgl_obj_on(lua_State *L)
{
    lua_lvgl_require_event_owner(L);
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    luaL_checktype(L, 2, LUA_TSTRING);
    const char *name = lua_tostring(L, 2);
    lv_event_code_t code = LV_EVENT_ALL;
    const char *canonical = NULL;
    lua_lvgl_event_sub_t *sub;
    esp_err_t err;
    int callback_ref;
    lv_obj_t *obj;
    const char *obj_error = NULL;

    luaL_checktype(L, 3, LUA_TFUNCTION);
    if (!lua_lvgl_event_code_for_name(name, &code, &canonical)) {
        return luaL_error(L, "lvgl unknown event name: %s", name);
    }

    lua_pushvalue(L, 3);
    callback_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    if (callback_ref == LUA_NOREF || callback_ref == LUA_REFNIL) {
        return luaL_error(L, "lvgl event ref allocation failed");
    }

    sub = (lua_lvgl_event_sub_t *)calloc(1, sizeof(*sub));
    if (!sub) {
        luaL_unref(L, LUA_REGISTRYINDEX, callback_ref);
        return luaL_error(L, "lvgl event sub allocation failed");
    }
    sub->callback_ref = callback_ref;
    sub->code = code;
    sub->event_name = canonical;

    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        luaL_unref(L, LUA_REGISTRYINDEX, callback_ref);
        free(sub);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, NULL, &obj_error);
    if (!obj) {
        lua_lvgl_unlock(L);
        luaL_unref(L, LUA_REGISTRYINDEX, callback_ref);
        free(sub);
        return luaL_error(L, "%s", obj_error);
    }

    sub->record = ud->record;
    sub->next = ud->record->events;
    ud->record->events = sub;
    if (ud->record->type == LUA_LVGL_OBJ_CONTAINER && lua_lvgl_is_pointer_event(code)) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_add_event_cb(obj, lua_lvgl_event_trampoline, code, sub);
    lua_lvgl_unlock(L);

    lua_pushlightuserdata(L, sub);
    return 1;
}

typedef bool (*lua_lvgl_sub_match_fn)(const lua_lvgl_event_sub_t *sub, const void *ctx);

static int lua_lvgl_off_matching_locked(lua_lvgl_obj_record_t *record,
                                        lv_obj_t *obj,
                                        lua_lvgl_sub_match_fn match,
                                        const void *ctx)
{
    lua_lvgl_event_sub_t *cur;
    lua_lvgl_event_sub_t *next;
    int removed = 0;

    if (!record) {
        return 0;
    }
    for (cur = record->events; cur != NULL; cur = next) {
        next = cur->next;
        if (match && !match(cur, ctx)) {
            continue;
        }
        if (obj && lv_obj_is_valid(obj)) {
            lv_obj_remove_event_cb_with_user_data(obj, lua_lvgl_event_trampoline, cur);
        }
        lua_lvgl_detach_sub_locked(record, cur);
        removed++;
    }
    return removed;
}

static bool lua_lvgl_match_handle(const lua_lvgl_event_sub_t *sub, const void *ctx)
{
    return sub == (const lua_lvgl_event_sub_t *)ctx;
}

static bool lua_lvgl_match_code(const lua_lvgl_event_sub_t *sub, const void *ctx)
{
    return sub->code == *(const lv_event_code_t *)ctx;
}

static bool lua_lvgl_match_all(const lua_lvgl_event_sub_t *sub, const void *ctx)
{
    (void)sub;
    (void)ctx;
    return true;
}

int lua_lvgl_obj_off(lua_State *L)
{
    lua_lvgl_require_event_owner(L);
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int top = lua_gettop(L);
    esp_err_t err;
    lv_obj_t *obj;
    const char *obj_error = NULL;
    int removed = 0;
    int filter_kind = 0;
    const lua_lvgl_event_sub_t *handle = NULL;
    lv_event_code_t code = LV_EVENT_ALL;

    if (top < 2 || lua_isnoneornil(L, 2)) {
        filter_kind = 0;
    } else if (lua_islightuserdata(L, 2)) {
        filter_kind = 1;
        handle = (const lua_lvgl_event_sub_t *)lua_touserdata(L, 2);
    } else if (lua_type(L, 2) == LUA_TSTRING) {
        const char *name = lua_tostring(L, 2);
        if (!lua_lvgl_event_code_for_name(name, &code, NULL)) {
            return luaL_error(L, "lvgl unknown event name: %s", name);
        }
        filter_kind = 2;
    } else {
        return luaL_argerror(L, 2, "expected handle (light userdata), event name (string), or nothing");
    }

    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, NULL, &obj_error);
    (void)obj_error;

    if (filter_kind == 0) {
        removed = lua_lvgl_off_matching_locked(ud->record, obj, lua_lvgl_match_all, NULL);
    } else if (filter_kind == 1) {
        removed = lua_lvgl_off_matching_locked(ud->record, obj, lua_lvgl_match_handle, handle);
    } else {
        removed = lua_lvgl_off_matching_locked(ud->record, obj, lua_lvgl_match_code, &code);
    }

    lua_lvgl_pending_unref_t *pending = lua_lvgl_take_pending_unrefs_locked(lua_lvgl_state(L));
    lua_lvgl_unlock(L);
    lua_lvgl_unref_pending_list(L, pending);

    lua_pushinteger(L, removed);
    return 1;
}

typedef struct {
    int callback_ref;
    const char *event_name;
    lua_lvgl_obj_record_t *record;
    bool oneshot;
    bool synthetic;
    bool has_point;
    int32_t pt_x;
    int32_t pt_y;
    lv_dir_t gesture_dir;
    int64_t queued_us;
} lua_lvgl_dispatched_event_t;

static bool lua_lvgl_pop_event_snapshot(lua_State *L, lua_lvgl_dispatched_event_t *out)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_state_lock(lv);
    lua_lvgl_pending_unref_t *pending = NULL;
    bool found = false;

    if (err != ESP_OK) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->callback_ref = LUA_NOREF;
    while (true) {
        lua_lvgl_event_sub_t *sub = lua_lvgl_dequeue_sub_locked(lv);
        if (!sub) {
            break;
        }
        if (sub->dead) {
            lua_lvgl_destroy_unqueued_sub_locked(lv, sub);
            continue;
        }
        out->callback_ref = sub->callback_ref;
        out->event_name = sub->event_name;
        out->oneshot = sub->oneshot;
        out->synthetic = sub->dispatched_synthetic;
        out->has_point = sub->dispatched_has_point;
        out->pt_x = sub->dispatched_pt_x;
        out->pt_y = sub->dispatched_pt_y;
        out->gesture_dir = sub->dispatched_gesture_dir;
        out->queued_us = sub->dispatched_queued_us;
        if (!sub->oneshot && sub->record && sub->record->valid) {
            lua_lvgl_record_ref(sub->record);
            out->record = sub->record;
        }
        if (sub->oneshot) {
            free(sub);
        }
        found = true;
        break;
    }
    pending = lua_lvgl_take_pending_unrefs_locked(lv);
    lua_lvgl_state_unlock(lv);
    lua_lvgl_unref_pending_list(L, pending);
    return found;
}

#ifndef __EMSCRIPTEN__
static bool lua_lvgl_wait_ready(void *ctx)
{
    const lua_lvgl_state_t *lv = ctx;
    return lv && atomic_load(&lv->has_events);
}

static const claw_lua_wait_ops_t s_lvgl_wait_ops = {
    .ready = lua_lvgl_wait_ready,
};

static bool lua_lvgl_events_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_lvgl_state_t **ud = luaL_testudata(L, index, LUA_LVGL_EVENTS_MT);
    if (!ud || !*ud || !(*ud)->runtime_initialized || (*ud)->runtime_owner != L) {
        return false;
    }
    out->ops = &s_lvgl_wait_ops;
    out->ctx = *ud;
    return true;
}

static const claw_lua_wait_adapter_t s_lvgl_wait_adapter = {
    .get_source = lua_lvgl_events_get_source,
};
#endif

void lua_lvgl_events_register_metatable(lua_State *L)
{
    if (luaL_newmetatable(L, LUA_LVGL_EVENTS_MT)) {
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
#ifndef __EMSCRIPTEN__
        claw_lua_wait_register_metatable(L, -1, &s_lvgl_wait_adapter);
#endif
    }
    lua_pop(L, 1);
}

static int lua_lvgl_events_source(lua_State *L)
{
    lua_lvgl_require_event_owner(L);
    lua_lvgl_state_t **ud = lua_newuserdatauv(L, sizeof(*ud), 0);
    *ud = lua_lvgl_state(L);
    luaL_setmetatable(L, LUA_LVGL_EVENTS_MT);
    return 1;
}

static int lua_lvgl_drain_events_for(lua_State *L, int timeout_ms, lua_Integer limit)
{
    int processed = 0;
    int64_t deadline_us = timeout_ms > 0 ? esp_timer_get_time() + (int64_t)timeout_ms * 1000 : 0;

    while (processed < limit) {
        lua_lvgl_dispatched_event_t ev;

#ifdef __EMSCRIPTEN__
        lua_lvgl_state_t *lv = lua_lvgl_state(L);
        if (lua_lvgl_state_lock(lv) == ESP_OK) {
            if (lv->runtime_initialized) {
                (void)lv_timer_handler();
            }
            lua_lvgl_state_unlock(lv);
        }
#endif

        if (claw_lua_runtime_stop_requested(L)) {
            break;
        }
        if (deadline_us && esp_timer_get_time() >= deadline_us) {
            break;
        }

        if (!lua_lvgl_pop_event_snapshot(L, &ev)) {
            if (timeout_ms <= 0) {
                break;
            }
#ifdef __EMSCRIPTEN__
            vTaskDelay(pdMS_TO_TICKS(10));
#else
            const claw_lua_wait_source_t src = {
                .ops = &s_lvgl_wait_ops,
                .ctx = lua_lvgl_state(L),
            };
            (void)claw_lua_wait_any_until_try(L, &src, 1, deadline_us, NULL);
#endif
            continue;
        }

        lua_rawgeti(L, LUA_REGISTRYINDEX, ev.callback_ref);
        if (ev.oneshot) {
            luaL_unref(L, LUA_REGISTRYINDEX, ev.callback_ref);
        }
        lua_createtable(L, 0, 8);
        if (ev.event_name) {
            lua_pushstring(L, ev.event_name);
            lua_pushvalue(L, -1);
            lua_setfield(L, -3, "event");
            lua_setfield(L, -2, "code");
        }
        if (ev.record) {
            if (lua_lvgl_push_record(L, ev.record)) {
                lua_setfield(L, -2, "target");
            }
        }
        lua_pushboolean(L, ev.synthetic);
        lua_setfield(L, -2, "synthetic");
        lua_pushnumber(L, (lua_Number)(esp_timer_get_time() - ev.queued_us));
        lua_setfield(L, -2, "queue_latency_us");
        if (ev.has_point) {
            lua_pushinteger(L, ev.pt_x);
            lua_setfield(L, -2, "x");
            lua_pushinteger(L, ev.pt_y);
            lua_setfield(L, -2, "y");
        }
        if (ev.gesture_dir != LV_DIR_NONE) {
            lua_pushstring(L, gesture_dir_name(ev.gesture_dir));
            lua_setfield(L, -2, "gesture_dir");
        }

        if (claw_lua_runtime_pcall(L, 1, 0) != LUA_OK) {
            if (claw_lua_runtime_stop_requested(L)) {
                lua_pop(L, 1);
                break;
            }
            const char *msg = lua_tostring(L, -1);

            claw_lua_runtime_log(L, "lvgl.callback", msg ? msg : "callback failed");
            ESP_LOGE(TAG, "lvgl event callback error: %s", msg ? msg : "(nil)");
            lua_pop(L, 1);
        }
        processed++;
    }
    claw_lua_runtime_check_interrupt(L);
    return processed;
}

static int lua_lvgl_process_events(lua_State *L)
{
    lua_lvgl_require_event_owner(L);
    lua_Integer timeout_raw = lua_isnoneornil(L, 1) ? 0 : luaL_checkinteger(L, 1);
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    int count;

    if (!lv->runtime_initialized) {
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    luaL_argcheck(L, timeout_raw >= 0 && timeout_raw <= 60000, 1, "timeout_ms must be in [0, 60000]");
    lua_Integer limit = luaL_optinteger(L, 2, LUA_MAXINTEGER);
    luaL_argcheck(L, limit > 0, 2, "positive event limit required");
    count = lua_lvgl_drain_events_for(L, (int)timeout_raw, limit);
    lua_pushinteger(L, count);
    return 1;
}

static int lua_lvgl_run(lua_State *L)
{
    lua_lvgl_require_event_owner(L);
    int period_ms = 200;
    int total = 0;
    lua_lvgl_state_t *lv = lua_lvgl_state(L);

    if (!lv->runtime_initialized) {
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    static const char *const run_fields[] = {"period_ms", NULL};

    lua_lvgl_check_opt_fields(L, 1, "run", LUA_LVGL_OPT_FIELDS(run_fields));
    if (lua_lvgl_opt_table(L, 1)) {
        period_ms = lua_lvgl_get_opt_int_field(L, 1, "period_ms", period_ms);
        if (period_ms <= 0) {
            period_ms = 1;
        }
    }
    while (!claw_lua_runtime_stop_requested(L)) {
        total += lua_lvgl_drain_events_for(L, period_ms, LUA_MAXINTEGER);
    }
    claw_lua_runtime_check_interrupt(L);
    lua_pushinteger(L, total);
    return 1;
}

const luaL_Reg lua_lvgl_event_module_funcs[] = {
    {"process_events", lua_lvgl_process_events},
    {"run", lua_lvgl_run},
    {"events", lua_lvgl_events_source},
    {NULL, NULL},
};
