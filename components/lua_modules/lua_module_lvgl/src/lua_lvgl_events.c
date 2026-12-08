/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 *   - LVGL events fire on the LVGL task. The trampoline here MUST NOT call
 *     into the Lua state directly: the script lives on a separate Lua runtime
 *     job task, and the Lua VM is single-threaded per state. Instead the
 *     trampoline only enqueues the matching `lua_lvgl_event_sub_t *` onto
 *     the state's `event_queue_head/tail`.
 *
 *   - The script periodically calls `lvgl.process_events([timeout_ms])` or
 *     `lvgl.run([opts])`. Both run on the script task. They pop subs off
 *     the queue (under lua_lvgl_lock(L)), then drop the lock and invoke
 *     `lua_pcall` so callbacks may freely call `lvgl.*` (which itself
 *     re-acquires the lock).
 *
 *   - All `luaL_unref` operations also need the script task. Anywhere we
 *     would unref but we might be on the LVGL task (for example inside
 *     `LV_EVENT_DELETE` triggered by `lv_obj_delete()` chained from a
 *     callback handler), the registry ref is appended to
 *     the state's `pending_unrefs` instead. The script task drains that list
 *     during process_events / run / deinit.
 *
 *   - `obj:off()` runs on the script task, so it can free non-queued subs
 *     immediately by calling luaL_unref directly. If the sub is currently
 *     queued, off() marks it `dead` and lets process_events do the free.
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
    {"clicked",       LV_EVENT_CLICKED},
    {"pressed",       LV_EVENT_PRESSED},
    {"released",      LV_EVENT_RELEASED},
    {"long_pressed",  LV_EVENT_LONG_PRESSED},
    {"value_changed", LV_EVENT_VALUE_CHANGED},
    {"focused",       LV_EVENT_FOCUSED},
    {"defocused",     LV_EVENT_DEFOCUSED},
    {"ready",         LV_EVENT_READY},
    {"cancel",        LV_EVENT_CANCEL},
};

#define LUA_LVGL_EVENT_NAME_COUNT \
    (sizeof(s_event_names) / sizeof(s_event_names[0]))

static bool lua_lvgl_event_code_for_name(const char *name, lv_event_code_t *out)
{
    if (!name || !out) {
        return false;
    }
    for (size_t i = 0; i < LUA_LVGL_EVENT_NAME_COUNT; i++) {
        if (strcmp(name, s_event_names[i].name) == 0) {
            *out = s_event_names[i].code;
            return true;
        }
    }
    return false;
}

void lua_lvgl_queue_pending_unref_locked(lua_lvgl_state_t *lv, int ref)
{
    lua_lvgl_pending_unref_t *node;

    if (ref == LUA_NOREF || ref == LUA_REFNIL) {
        return;
    }
    node = (lua_lvgl_pending_unref_t *)calloc(1, sizeof(*node));
    if (!node) {
        /* Best-effort: log and leak the registry slot rather than crash. */
        ESP_LOGE(TAG, "pending_unref alloc failed; leaking registry ref %d", ref);
        return;
    }
    node->ref = ref;
    node->next = lv->pending_unrefs;
    lv->pending_unrefs = node;
}

void lua_lvgl_drain_pending_unrefs_locked(lua_lvgl_state_t *lv, lua_State *L)
{
    lua_lvgl_pending_unref_t *node = lv->pending_unrefs;

    lv->pending_unrefs = NULL;
    while (node) {
        lua_lvgl_pending_unref_t *next = node->next;

        if (L && node->ref != LUA_NOREF && node->ref != LUA_REFNIL) {
            luaL_unref(L, LUA_REGISTRYINDEX, node->ref);
        }
        free(node);
        node = next;
    }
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
    return head;
}

/* Note: We hold lua_lvgl_lock(L) because lv_timer_handler is invoked under
 * that lock by lua_lvgl_task. Coalesce repeated fires while a sub is still
 * pending so the script never gets a queue blowup; for typical UI events
 * (click/value_changed/focus) this matches user expectations of "act on
 * the latest event". */
static void lua_lvgl_event_trampoline(lv_event_t *e)
{
    lua_lvgl_event_sub_t *sub = (lua_lvgl_event_sub_t *)lv_event_get_user_data(e);

    if (!sub || sub->dead || !sub->record || sub->callback_ref == LUA_NOREF) {
        return;
    }
    lua_lvgl_state_t *lv = sub->record->state;
    sub->synthetic |= lua_lvgl_event_is_synthetic(lv, e);
    if (sub->queued) {
        return;
    }
    lua_lvgl_enqueue_sub_locked(lv, sub);
}

/* Free a sub that is NOT in the dispatch queue. Caller holds the lock and
 * is responsible for having already removed it from record->events. */
static void lua_lvgl_destroy_unqueued_sub_locked(lua_lvgl_state_t *lv, lua_lvgl_event_sub_t *sub)
{
    if (!sub) {
        return;
    }
    lua_lvgl_queue_pending_unref_locked(lv, sub->callback_ref);
    sub->callback_ref = LUA_NOREF;
    free(sub);
}

/* Drop the sub from record->events (caller holds lock) and either free it
 * now (if not queued) or mark it dead (so process_events frees it on
 * dequeue). When the LVGL widget still exists, the caller should
 * lv_obj_remove_event_cb_with_user_data() before calling us; for the
 * record-release path the LVGL widget is being destroyed anyway. */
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
    /* Detach before freeing: borrowed objects can outlive the Lua session. */
    sub = record->events;
    record->events = NULL;
    while (sub) {
        lua_lvgl_event_sub_t *next = sub->next;

        if (record->obj && lv_obj_is_valid(record->obj)) {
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

int lua_lvgl_obj_on(lua_State *L)
{
    lua_lvgl_require_event_owner(L);
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *name = luaL_checkstring(L, 2);
    lv_event_code_t code = LV_EVENT_ALL;
    lua_lvgl_event_sub_t *sub;
    esp_err_t err;
    int callback_ref;
    lv_obj_t *obj;
    const char *obj_error = NULL;

    luaL_checktype(L, 3, LUA_TFUNCTION);
    if (!lua_lvgl_event_code_for_name(name, &code)) {
        return luaL_error(L, "lvgl unknown event name: %s", name);
    }

    /* Pin the callback in the registry first. We luaL_ref before taking
     * the lock so the brief Lua-stack manipulation never races with the
     * LVGL task taking the lock for tick handling. */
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
    lv_obj_add_event_cb(obj, lua_lvgl_event_trampoline, code, sub);

    lua_lvgl_unlock(L);

    /* Return the sub as a light userdata handle. Lua keeps a stable
     * pointer; subsequent obj:off(handle) validates it by walking
     * record->events so freed pointers are rejected. */
    lua_pushlightuserdata(L, sub);
    return 1;
}

/* Detach + destroy every sub matching the predicate. Returns the count. */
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

    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    /* Tolerate already-deleted widgets: off() on a stale handle simply
     * removes whatever is still tracked on the record without touching
     * LVGL. validate_ud is only used to fetch the live obj pointer for
     * lv_obj_remove_event_cb_with_user_data; if the obj is gone we still
     * walk record->events to free remaining subs. */
    obj = lua_lvgl_validate_ud_locked(ud, NULL, &obj_error);
    (void)obj_error;

    if (top < 2 || lua_isnoneornil(L, 2)) {
        removed = lua_lvgl_off_matching_locked(ud->record, obj, lua_lvgl_match_all, NULL);
    } else if (lua_islightuserdata(L, 2)) {
        const lua_lvgl_event_sub_t *handle =
            (const lua_lvgl_event_sub_t *)lua_touserdata(L, 2);

        removed = lua_lvgl_off_matching_locked(ud->record, obj, lua_lvgl_match_handle, handle);
    } else if (lua_type(L, 2) == LUA_TSTRING) {
        const char *name = lua_tostring(L, 2);
        lv_event_code_t code = LV_EVENT_ALL;

        if (!lua_lvgl_event_code_for_name(name, &code)) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "lvgl unknown event name: %s", name);
        }
        removed = lua_lvgl_off_matching_locked(ud->record, obj, lua_lvgl_match_code, &code);
    } else {
        lua_lvgl_unlock(L);
        return luaL_argerror(L, 2, "expected handle (light userdata), event name (string), or nothing");
    }

    /* obj:off runs on the script task, so we can drain immediately. */
    lua_lvgl_drain_pending_unrefs_locked(lua_lvgl_state(L), L);
    lua_lvgl_unlock(L);

    lua_pushinteger(L, removed);
    return 1;
}

/* Drain one queued event under the lock; returns the popped sub or NULL.
 * Also drains pending unrefs while the lock is held. */
static lua_lvgl_event_sub_t *lua_lvgl_pop_event_with_drain(lua_State *L)
{
    lua_lvgl_event_sub_t *sub;
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_state_lock(lv);

    if (err != ESP_OK) {
        return NULL;
    }
    sub = lua_lvgl_dequeue_sub_locked(lv);
    lua_lvgl_drain_pending_unrefs_locked(lv, L);
    lua_lvgl_state_unlock(lv);
    return sub;
}

static void lua_lvgl_destroy_dead_sub(lua_State *L, lua_lvgl_event_sub_t *sub)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_state_lock(lv);

    if (err == ESP_OK) {
        lua_lvgl_destroy_unqueued_sub_locked(lv, sub);
        lua_lvgl_drain_pending_unrefs_locked(lv, L);
        lua_lvgl_state_unlock(lv);
    } else {
        /* Lock failed (very unlikely). Best-effort direct unref; we are on
         * the script task so it is safe even without our mutex. */
        if (sub->callback_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, sub->callback_ref);
        }
        free(sub);
    }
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

/* Drain events for up to timeout_ms (0 = single non-blocking pass) or until
 * Lua runtime signals stop. Returns the number of callbacks invoked. */
static int lua_lvgl_drain_events_for(lua_State *L, int timeout_ms, lua_Integer limit)
{
    int processed = 0;
    int64_t deadline_us = timeout_ms > 0 ? esp_timer_get_time() + (int64_t)timeout_ms * 1000 : 0;

    while (processed < limit) {
        lua_lvgl_event_sub_t *sub;
        int callback_ref;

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

        sub = lua_lvgl_pop_event_with_drain(L);
        if (!sub) {
            if (timeout_ms <= 0) {
                /* Non-blocking single pass: caller asked for "drain what's
                 * there now". */
                break;
            }
#ifdef __EMSCRIPTEN__
            /* The browser RAF cadence needs headroom beyond a 20 ms sleep;
             * otherwise any render work drops the simulator below 50 fps. */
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
        if (sub->dead) {
            lua_lvgl_destroy_dead_sub(L, sub);
            continue;
        }

        callback_ref = sub->callback_ref;
        bool synthetic = sub->dispatched_synthetic;
        /* sub may be detached by user-installed callback below (e.g.
         * obj:off in the handler). That path either frees sub or marks it
         * dead; either way we are done with it for this fire. */

        lua_rawgeti(L, LUA_REGISTRYINDEX, callback_ref);
        lua_createtable(L, 0, 2);
        lua_pushboolean(L, synthetic); lua_setfield(L, -2, "synthetic");
        lua_pushnumber(L, (lua_Number)(esp_timer_get_time() - sub->dispatched_queued_us));
        lua_setfield(L, -2, "queue_latency_us");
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
    int timeout_ms = lua_isnoneornil(L, 1) ? 0 : (int)luaL_checkinteger(L, 1);
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    int count;

    if (!lv->runtime_initialized) {
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    if (timeout_ms < 0) {
        timeout_ms = 0;
    }
    lua_Integer limit = luaL_optinteger(L, 2, LUA_MAXINTEGER);
    luaL_argcheck(L, limit > 0, 2, "positive event limit required");
    count = lua_lvgl_drain_events_for(L, timeout_ms, limit);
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
