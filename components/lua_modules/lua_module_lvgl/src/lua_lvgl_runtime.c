/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

static const char *TAG = "lua_lvgl";

esp_err_t lua_lvgl_state_create(claw_lua_runtime_handle_t runtime, const char *data_root, lua_lvgl_state_t **out_state)
{
    ESP_RETURN_ON_FALSE(runtime && data_root && data_root[0] && out_state, ESP_ERR_INVALID_ARG, TAG,
                        "state argument missing");
    lua_lvgl_state_t *lv = calloc(1, sizeof(*lv));
    ESP_RETURN_ON_FALSE(lv, ESP_ERR_NO_MEM, TAG, "state allocation failed");
    esp_err_t err = lua_lvgl_set_data_root(lv, data_root);
    if (err != ESP_OK) {
        free(lv);
        return err;
    }
    lv->mutex = xSemaphoreCreateMutex();
    if (!lv->mutex) {
        free(lv);
        return ESP_ERR_NO_MEM;
    }
    lv->runtime = runtime;
    *out_state = lv;
    return ESP_OK;
}

void lua_lvgl_state_destroy(void *state)
{
    lua_lvgl_state_t *lv = state;

    if (!lv) {
        return;
    }
    if (lv->display_session) {
        /* Every VM of the runtime is closed, so pending Lua references are dropped without unref. */
        lv->runtime_owner = NULL;
        (void)lua_lvgl_deinit_runtime(lv);
    }
    lua_lvgl_sweep_records_locked(lv);
    lua_lvgl_record_index_clear_locked(lv);
    lua_lvgl_release_styles_locked(lv);
    lua_lvgl_release_fonts_locked(lv);
    vSemaphoreDelete(lv->mutex);
    free(lv);
}

lua_lvgl_state_t *lua_lvgl_state(lua_State *L)
{
    lua_lvgl_state_t *lv = claw_lua_module_context(L, LUA_MODULE_LVGL_NAME);

    if (!lv) {
        luaL_error(L, "lvgl module is not registered with this runtime");
    }
    return lv;
}

static void lua_lvgl_exit_request_cb(display_service_session_handle_t session, void *user_ctx)
{
    (void)session;
    lua_lvgl_state_t *lv = user_ctx;
    const claw_execution_context_t context = {.source = CLAW_EXECUTION_SERVICE, .principal = "display-gesture"};
    if (!lv->job_id[0]) {
        return;
    }
    esp_err_t err = claw_lua_runtime_cancel(lv->runtime, CLAW_LUA_JOB_BY_ID, lv->job_id, &context, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "exit gesture cancellation failed: %s", esp_err_to_name(err));
    }
}

esp_err_t lua_lvgl_state_lock(lua_lvgl_state_t *lv)
{
    bool took_display = display_service_has_exclusive_session();
    esp_err_t err;

    if (took_display) {
        err = display_service_lock();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "display service lock failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    if (xSemaphoreTake(lv->mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        if (took_display) {
            display_service_unlock();
        }
        return ESP_ERR_TIMEOUT;
    }
    lv->exclusive_locked = took_display;
    return ESP_OK;
}

void lua_lvgl_state_unlock(lua_lvgl_state_t *lv)
{
    bool unlock_display = lv->exclusive_locked;

    lv->exclusive_locked = false;
    if (lv->records_dirty) {
        lua_lvgl_sweep_records_locked(lv);
    }
    xSemaphoreGive(lv->mutex);
    if (unlock_display) {
        display_service_unlock();
    }
}

esp_err_t lua_lvgl_lock(lua_State *L)
{
    return lua_lvgl_state_lock(lua_lvgl_state(L));
}

void lua_lvgl_unlock(lua_State *L)
{
    lua_lvgl_state_unlock(lua_lvgl_state(L));
}

int lua_lvgl_error_esp(lua_State *L, const char *what, esp_err_t err)
{
    return luaL_error(L, "lvgl %s failed: %s", what, esp_err_to_name(err));
}

static esp_err_t lua_lvgl_quiesce_runtime(lua_lvgl_state_t *lv)
{
    esp_err_t err = lua_lvgl_state_lock(lv);

    if (err != ESP_OK) {
        return err;
    }
    if (lv->runtime_initialized) {
        lv->runtime_initialized = false;
    }
    lua_lvgl_state_unlock(lv);
    return ESP_OK;
}

static void lua_lvgl_drain_event_queue_locked(lua_lvgl_state_t *lv)
{
    while (lv->event_queue_head) {
        lua_lvgl_event_sub_t *sub = lv->event_queue_head;

        lv->event_queue_head = sub->queue_next;
        sub->queue_next = NULL;
        sub->queued = false;
        lua_lvgl_queue_pending_unref_locked(lv, sub->callback_ref);
        sub->callback_ref = LUA_NOREF;
        free(sub);
    }
    lv->event_queue_tail = NULL;
    atomic_store(&lv->has_events, false);
}

static void lua_lvgl_delete_owned_objects_locked(lua_lvgl_state_t *lv)
{
    if (lv->root_screen != NULL && lv_obj_is_valid(lv->root_screen)) {
        lv_obj_delete(lv->root_screen);
        lv->root_screen = NULL;
    }

    for (lua_lvgl_obj_record_t *record = lv->records; record != NULL; record = record->next) {
        if (record->generation == lv->generation &&
                record->owned &&
                record->valid &&
                record->obj != NULL) {
            lv_obj_delete(record->obj);
        }
    }
}

static void root_screen_delete_cb(lv_event_t *event)
{
    lua_lvgl_state_t *lv = lv_event_get_user_data(event);
    if (lv && lv_event_get_code(event) == LV_EVENT_DELETE && lv_event_get_target_obj(event) == lv->root_screen) {
        lv->root_screen = NULL;
    }
}

static void lua_lvgl_release_runtime_locked(lua_lvgl_state_t *lv)
{
    lua_State *owner = lv->runtime_owner;

    /* Delete widgets before releasing shared styles and fonts that they reference. */
    /* Repoint global keyboard user maps using a live keyboard before deleting widgets. */
    lua_lvgl_release_kb_maps_locked(lv);
    lua_lvgl_delete_owned_objects_locked(lv);
    lua_lvgl_invalidate_records_locked(lv);
    lua_lvgl_sweep_records_locked(lv);
    lua_lvgl_record_index_clear_locked(lv);
    lua_lvgl_release_styles_locked(lv);
    lua_lvgl_release_fonts_locked(lv);
    lua_lvgl_drain_event_queue_locked(lv);
    lua_lvgl_drain_pending_unrefs_locked(lv, owner);
    lua_lvgl_release_fs_locked(lv);
    lv->width = 0;
    lv->height = 0;
    lv->display = NULL;
    lv->root_screen = NULL;
    lv->top_layer = NULL;
    lv->runtime_initialized = false;
    lv->runtime_owner = NULL;
    claw_lua_ipc_clear_signal(lv->ipc_owner, CLAW_IPC_LVGL);
    claw_lua_ipc_release(lv->ipc_owner);
    lv->ipc_owner = NULL;
    lv->generation++;
}

static void lua_lvgl_session_cleanup_cb(display_service_session_handle_t session, void *user_ctx)
{
    (void)session;
    lua_lvgl_state_t *lv = user_ctx;

    if (xSemaphoreTake(lv->mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG, "lvgl session cleanup lock timeout");
        return;
    }
    lua_lvgl_release_runtime_locked(lv);
    lv->job_id[0] = '\0';
    xSemaphoreGive(lv->mutex);
}

esp_err_t lua_lvgl_deinit_runtime(lua_lvgl_state_t *lv)
{
    esp_err_t err;
    display_service_session_handle_t session = lv->display_session;

    err = lua_lvgl_quiesce_runtime(lv);
    if (err != ESP_OK) {
        return err;
    }

    if (session != NULL) {
        err = display_service_close(session);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "display session close failed: %s", esp_err_to_name(err));
            return err;
        }
        lv->display_session = NULL;
    } else {
        err = lua_lvgl_state_lock(lv);
        if (err != ESP_OK) {
            return err;
        }
        lua_lvgl_release_runtime_locked(lv);
        lua_lvgl_state_unlock(lv);
    }
    return ESP_OK;
}

static int lua_lvgl_init(lua_State *L)
{
    int buffer_lines = LUA_MODULE_LVGL_DEFAULT_BUFFER_LINES;
    int tick_ms = LUA_MODULE_LVGL_DEFAULT_TICK_MS;
    int task_period_ms = LUA_MODULE_LVGL_DEFAULT_TASK_PERIOD_MS;
    lv_color_t bg_color;
    bool has_bg_color = false;
    const char *job_id = claw_lua_runtime_job_id(L);
    lv_display_t *display = NULL;
    lv_obj_t *root_screen = NULL;
    display_service_session_handle_t session = NULL;
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err;

    static const char *const init_fields[] = {"buffer_lines", "tick_ms", "task_period_ms", "bg_color", NULL};

    lua_lvgl_check_opt_fields(L, 1, "init", LUA_LVGL_OPT_FIELDS(init_fields));
    if (lua_lvgl_opt_table(L, 1)) {
        buffer_lines = lua_lvgl_get_opt_int_field(L, 1, "buffer_lines", buffer_lines);
        tick_ms = lua_lvgl_get_opt_int_field(L, 1, "tick_ms", tick_ms);
        task_period_ms = lua_lvgl_get_opt_int_field(L, 1, "task_period_ms", task_period_ms);
        if (lua_getfield(L, 1, "bg_color") != LUA_TNIL) {
            luaL_argcheck(L, lua_lvgl_parse_color(L, -1, &bg_color) == ESP_OK, 1, "invalid bg_color");
            has_bg_color = true;
        }
        lua_pop(L, 1);
    }
    luaL_argcheck(L, buffer_lines > 0, 1, "buffer_lines must be positive");
    luaL_argcheck(L, tick_ms > 0, 1, "tick_ms must be positive");
    luaL_argcheck(L, task_period_ms > 0, 1, "task_period_ms must be positive");
    if (job_id == NULL) {
        return luaL_error(L, "lvgl init requires an asynchronous Lua job context");
    }
    if (claw_lua_ipc_background(L)) {
        return luaL_error(L, "background Apps cannot own a display");
    }

    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (lv->runtime_initialized) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl runtime is already initialized");
    }
    lua_lvgl_unlock(L);

    strlcpy(lv->job_id, job_id, sizeof(lv->job_id));
    err = display_service_open(&(display_service_session_config_t) {
        .owner_name = "lua_lvgl",
        .mode = DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL,
        .flags = DISPLAY_SERVICE_SESSION_FLAG_RESTORE_DEFAULT_ON_RELEASE,
        .cleanup_cb = lua_lvgl_session_cleanup_cb,
        .exit_request_cb = lua_lvgl_exit_request_cb,
        .user_ctx = lv,
        .display_config = {
            .buffer_lines = (uint32_t)buffer_lines,
            .tick_ms = (uint32_t)tick_ms,
            .task_period_ms = (uint32_t)task_period_ms,
        },
    }, &session);
    if (err != ESP_OK) {
        lv->job_id[0] = '\0';
        return lua_lvgl_error_esp(L, "open display session", err);
    }
    display = display_service_session_display(session);
    if (display == NULL) {
        (void)display_service_close(session);
        return luaL_error(L, "display service LVGL display is NULL");
    }

    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        (void)display_service_close(session);
        return lua_lvgl_error_esp(L, "lock", err);
    }
    err = lua_lvgl_register_fs_locked(lv);
    if (err != ESP_OK) {
        lua_lvgl_unlock(L);
        (void)display_service_close(session);
        return lua_lvgl_error_esp(L, "register fs", err);
    }
    root_screen = lv_obj_create(NULL);
    if (root_screen == NULL) {
        lua_lvgl_unlock(L);
        (void)display_service_close(session);
        return luaL_error(L, "lvgl root screen create failed");
    }
    // Keep lv->root_screen valid even when auto_del removes it without a Lua record.
    lv_obj_add_event_cb(root_screen, root_screen_delete_cb, LV_EVENT_DELETE, lv);
    if (has_bg_color) {
        lv_obj_set_style_bg_color(root_screen, bg_color, 0);
        lv_obj_set_style_bg_opa(root_screen, LV_OPA_COVER, 0);
    }
    err = display_service_session_load_screen_locked(session, root_screen);
    if (err != ESP_OK) {
        lv_obj_delete(root_screen);
        lua_lvgl_unlock(L);
        (void)display_service_close(session);
        return lua_lvgl_error_esp(L, "load root screen", err);
    }

    lv->display_session = session;
    lv->width = (int)lv_display_get_horizontal_resolution(display);
    lv->height = (int)lv_display_get_vertical_resolution(display);
    lv->display = display;
    lv->root_screen = root_screen;
    lv->runtime_initialized = true;
    lv->runtime_owner = L;
    lv->ipc_owner = claw_lua_ipc_self(L);
    claw_lua_ipc_retain(lv->ipc_owner);
    lua_lvgl_unlock(L);

    lua_pushboolean(L, 1);
    return 1;
}

static int lua_lvgl_deinit(lua_State *L)
{
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err;

    if (lv->runtime_initialized && lv->runtime_owner != L) {
        return luaL_error(L, "lvgl runtime is owned by another Lua job");
    }

    err = lua_lvgl_deinit_runtime(lv);

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "deinit", err);
    }
    lua_pushboolean(L, 1);
    return 1;
}

void lua_lvgl_exit_cleanup(lua_State *L)
{
    if (!L) {
        return;
    }
    lua_lvgl_state_t *lv = claw_lua_module_context(L, LUA_MODULE_LVGL_NAME);
    if (lv && lv->runtime_initialized && lv->runtime_owner == L) {
        ESP_LOGI(TAG, "Lua exit cleanup: deinitializing lvgl owned by exiting state");
        (void)lua_lvgl_deinit_runtime(lv);
    }
}

const luaL_Reg lua_lvgl_runtime_funcs[] = {
    {"init", lua_lvgl_init},
    {"deinit", lua_lvgl_deinit},
    {NULL, NULL},
};
