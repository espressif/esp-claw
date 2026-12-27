/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"

lua_lvgl_obj_ud_t *lua_lvgl_test_ud(lua_State *L, int index)
{
    void *ud = lua_touserdata(L, index);

    if (ud != NULL && lua_getmetatable(L, index)) {
        int found;

        lua_getfield(L, -1, "__lvgl_obj");
        found = lua_toboolean(L, -1);
        lua_pop(L, 2);
        if (found) {
            return (lua_lvgl_obj_ud_t *)ud;
        }
    }
    return NULL;
}

lua_lvgl_obj_ud_t *lua_lvgl_check_ud(lua_State *L, int index)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_test_ud(L, index);

    if (!ud) {
        luaL_argerror(L, index, "lvgl object expected");
    }
    return ud;
}

int lua_lvgl_call_void_method(lua_State *L, lua_lvgl_obj_type_t expected, void (*fn)(lv_obj_t *))
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, expected);

    fn(obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

lv_obj_t *lua_lvgl_lock_object(lua_State *L, lua_lvgl_obj_ud_t *ud, lua_lvgl_obj_type_t expected)
{
    esp_err_t err = lua_lvgl_lock(L);
    const char *error = NULL;
    lua_lvgl_obj_type_t type = LUA_LVGL_OBJ_GENERIC;
    lv_obj_t *obj;

    if (err != ESP_OK) {
        lua_lvgl_error_esp(L, "lock", err);
    }
    obj = lua_lvgl_validate_ud_locked(ud, &type, &error);
    if (!obj || (expected != LUA_LVGL_OBJ_ANY && type != expected)) {
        lua_lvgl_unlock(L);
        luaL_error(L, "%s", obj ? "lvgl widget type mismatch" : error);
    }
    return obj;
}

void lua_lvgl_record_ref(lua_lvgl_obj_record_t *record)
{
    if (record) {
        atomic_fetch_add(&record->refs, 1);
    }
}

void lua_lvgl_record_unref(lua_lvgl_obj_record_t *record)
{
    if (record && atomic_fetch_sub(&record->refs, 1) == 1) {
        free(record);
    }
}

void lua_lvgl_record_set_ext(lua_lvgl_obj_record_t *record, void *ext, void (*ext_free)(void *ext))
{
    if (!record) {
        return;
    }
    if (record->ext && record->ext_free) {
        record->ext_free(record->ext);
    } else if (record->ext) {
        free(record->ext);
    }
    record->ext = ext;
    record->ext_free = ext_free;
}

void lua_lvgl_record_release_resources(lua_lvgl_obj_record_t *record)
{
    if (!record) {
        return;
    }
    lua_lvgl_record_release_events_locked(record);
    lua_lvgl_record_set_ext(record, NULL, NULL);
    if (record->grid) {
        free(record->grid->cols);
        free(record->grid->rows);
        free(record->grid);
        record->grid = NULL;
    }
}

#define OBJ_HASH_TOMBSTONE ((lua_lvgl_obj_record_t *)(uintptr_t)1)
#define OBJ_HASH_INIT_CAP 64

static size_t obj_hash_slot(const lv_obj_t *obj, size_t cap)
{
    uintptr_t x = ((uintptr_t)obj >> 3) * UINT32_C(2654435761);
    return (size_t)x & (cap - 1);
}

static bool obj_hash_rehash_locked(lua_lvgl_state_t *lv, size_t new_cap)
{
    lua_lvgl_obj_record_t **buckets = calloc(new_cap, sizeof(*buckets));
    size_t live = 0;

    if (!buckets) {
        return false;
    }
    for (size_t i = 0; i < lv->obj_bucket_cap; i++) {
        lua_lvgl_obj_record_t *rec = lv->obj_buckets[i];
        if (rec && rec != OBJ_HASH_TOMBSTONE && rec->valid && rec->obj) {
            size_t idx = obj_hash_slot(rec->obj, new_cap);
            while (buckets[idx]) {
                idx = (idx + 1) & (new_cap - 1);
            }
            buckets[idx] = rec;
            live++;
        }
    }
    free(lv->obj_buckets);
    lv->obj_buckets = buckets;
    lv->obj_bucket_cap = new_cap;
    lv->obj_bucket_count = live;
    lv->obj_bucket_used = live;
    return true;
}

static bool obj_hash_insert_locked(lua_lvgl_state_t *lv, lua_lvgl_obj_record_t *record)
{
    if (!lv || !record || !record->obj) {
        return false;
    }
    if (lv->obj_bucket_cap == 0) {
        if (!obj_hash_rehash_locked(lv, OBJ_HASH_INIT_CAP)) {
            return false;
        }
    } else if ((lv->obj_bucket_used + 1) * 10 >= lv->obj_bucket_cap * 7) {
        size_t next_cap = (lv->obj_bucket_count * 2 < lv->obj_bucket_cap)
                          ? lv->obj_bucket_cap
                          : lv->obj_bucket_cap * 2;
        if (!obj_hash_rehash_locked(lv, next_cap)) {
            return false;
        }
    }

    size_t idx = obj_hash_slot(record->obj, lv->obj_bucket_cap);
    size_t first_tomb = SIZE_MAX;
    while (lv->obj_buckets[idx]) {
        lua_lvgl_obj_record_t *cur = lv->obj_buckets[idx];
        if (cur == OBJ_HASH_TOMBSTONE) {
            if (first_tomb == SIZE_MAX) {
                first_tomb = idx;
            }
        } else if (cur == record) {
            return true;
        }
        idx = (idx + 1) & (lv->obj_bucket_cap - 1);
    }
    if (first_tomb != SIZE_MAX) {
        lv->obj_buckets[first_tomb] = record;
    } else {
        lv->obj_buckets[idx] = record;
        lv->obj_bucket_used++;
    }
    lv->obj_bucket_count++;
    return true;
}

static void obj_hash_remove_locked(lua_lvgl_state_t *lv, const lv_obj_t *obj, const lua_lvgl_obj_record_t *record)
{
    if (!lv || !lv->obj_buckets || lv->obj_bucket_cap == 0 || !obj) {
        return;
    }
    size_t idx = obj_hash_slot(obj, lv->obj_bucket_cap);
    while (lv->obj_buckets[idx]) {
        if (lv->obj_buckets[idx] == record) {
            lv->obj_buckets[idx] = OBJ_HASH_TOMBSTONE;
            if (lv->obj_bucket_count > 0) {
                lv->obj_bucket_count--;
            }
            return;
        }
        idx = (idx + 1) & (lv->obj_bucket_cap - 1);
    }
}

lua_lvgl_obj_record_t *lua_lvgl_find_record_locked(const lua_lvgl_state_t *lv, const lv_obj_t *obj)
{
    if (!lv || !lv->obj_buckets || lv->obj_bucket_cap == 0 || !obj) {
        return NULL;
    }
    size_t idx = obj_hash_slot(obj, lv->obj_bucket_cap);
    while (lv->obj_buckets[idx]) {
        lua_lvgl_obj_record_t *cur = lv->obj_buckets[idx];
        if (cur != OBJ_HASH_TOMBSTONE && cur->valid && cur->obj == obj && cur->generation == lv->generation) {
            return cur;
        }
        idx = (idx + 1) & (lv->obj_bucket_cap - 1);
    }
    return NULL;
}

void lua_lvgl_record_index_clear_locked(lua_lvgl_state_t *lv)
{
    if (!lv) {
        return;
    }
    free(lv->obj_buckets);
    lv->obj_buckets = NULL;
    lv->obj_bucket_cap = 0;
    lv->obj_bucket_count = 0;
    lv->obj_bucket_used = 0;
}

static void record_mark_invalid_locked(lua_lvgl_obj_record_t *record)
{
    if (!record) {
        return;
    }
    lua_lvgl_record_release_resources(record);
    if (record->state && record->obj) {
        if (record->obj == record->state->root_screen) {
            record->state->root_screen = NULL;
        }
        if (record->obj == record->state->top_layer) {
            record->state->top_layer = NULL;
        }
        obj_hash_remove_locked(record->state, record->obj, record);
    }
    record->obj = NULL;
    if (record->valid) {
        record->valid = false;
        if (record->state) {
            record->state->records_dirty = true;
        }
    }
}

static void lua_lvgl_obj_delete_event_cb(lv_event_t *event)
{
    lua_lvgl_obj_record_t *record = (lua_lvgl_obj_record_t *)lv_event_get_user_data(event);

    if (!record || lv_event_get_code(event) != LV_EVENT_DELETE) {
        return;
    }
    record_mark_invalid_locked(record);
}

lv_obj_t *lua_lvgl_validate_ud_locked(const lua_lvgl_obj_ud_t *ud,
                                      lua_lvgl_obj_type_t *out_type,
                                      const char **out_error)
{
    lua_lvgl_obj_record_t *record = ud ? ud->record : NULL;
    lua_lvgl_state_t *lv = record ? record->state : NULL;

    if (!lv || !lv->runtime_initialized) {
        *out_error = "lvgl runtime is not initialized";
        return NULL;
    }
    if (record->generation != lv->generation) {
        *out_error = "lvgl object belongs to an old runtime";
        return NULL;
    }
    if (!record->valid || !record->obj) {
        *out_error = "lvgl object has been deleted";
        return NULL;
    }
    if (out_type) {
        *out_type = record->type;
    }
    return record->obj;
}

void lua_lvgl_sweep_records_locked(lua_lvgl_state_t *lv)
{
    lua_lvgl_obj_record_t **link = &lv->records;

    while (*link) {
        lua_lvgl_obj_record_t *record = *link;
        if (record->valid) {
            link = &record->next;
        } else {
            *link = record->next;
            record->next = NULL;
            lua_lvgl_record_unref(record);
        }
    }
    lv->records_dirty = false;
}

static int lua_lvgl_new_obj_ud(lua_State *L)
{
    lua_lvgl_obj_type_t type = (lua_lvgl_obj_type_t)lua_tointeger(L, 1);
    lua_lvgl_obj_ud_t *ud = (lua_lvgl_obj_ud_t *)lua_newuserdata(L, sizeof(*ud));
    ud->record = NULL;
    luaL_getmetatable(L, lua_lvgl_metatable_for_type(type));
    lua_setmetatable(L, -2);
    return 1;
}

lua_lvgl_obj_ud_t *lua_lvgl_push_obj_ex(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type, bool owned)
{
    if (!obj) {
        return NULL;
    }
    lua_pushcfunction(L, lua_lvgl_new_obj_ud);
    lua_pushinteger(L, type);
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        lua_pop(L, 1);
        return NULL;
    }
    lua_lvgl_obj_ud_t *ud = lua_touserdata(L, -1);
    lua_lvgl_state_t *lv = lua_lvgl_state(L);

    lua_lvgl_obj_record_t *existing = lua_lvgl_find_record_locked(lv, obj);
    if (existing) {
        lua_lvgl_record_ref(existing);
        existing->owned |= owned;
        ud->record = existing;
        return ud;
    }
    lua_lvgl_obj_record_t *record = calloc(1, sizeof(*record));
    if (!record) {
        lua_pop(L, 1);
        return NULL;
    }
    atomic_init(&record->refs, 2);
    record->state = lv;
    record->obj = obj;
    record->generation = lv->generation;
    record->diagnostic_id = ++lv->next_diagnostic_id;
    record->type = type;
    record->valid = true;
    record->owned = owned;
    if (!obj_hash_insert_locked(lv, record)) {
        free(record);
        lua_pop(L, 1);
        return NULL;
    }
    if (!lv_obj_add_event_cb(obj, lua_lvgl_obj_delete_event_cb, LV_EVENT_DELETE, record)) {
        obj_hash_remove_locked(lv, obj, record);
        free(record);
        lua_pop(L, 1);
        return NULL;
    }
    record->next = lv->records;
    lv->records = record;
    ud->record = record;
    return ud;
}

lua_lvgl_obj_ud_t *lua_lvgl_push_obj(lua_State *L, lv_obj_t *obj, lua_lvgl_obj_type_t type)
{
    return lua_lvgl_push_obj_ex(L, obj, type, true);
}

/* Wraps an existing record whose refcount was already incremented by the caller. */
lua_lvgl_obj_ud_t *lua_lvgl_push_record(lua_State *L, lua_lvgl_obj_record_t *record)
{
    if (!record) {
        return NULL;
    }
    lua_pushcfunction(L, lua_lvgl_new_obj_ud);
    lua_pushinteger(L, record->type);
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        lua_pop(L, 1);
        lua_lvgl_record_unref(record);
        return NULL;
    }
    lua_lvgl_obj_ud_t *ud = (lua_lvgl_obj_ud_t *)lua_touserdata(L, -1);
    ud->record = record;
    return ud;
}

void lua_lvgl_invalidate_records_locked(lua_lvgl_state_t *lv)
{
    lua_lvgl_obj_record_t *record;

    for (record = lv->records; record != NULL; record = record->next) {
        if (record->generation == lv->generation) {
            if (record->valid && record->obj) {
                lv_obj_remove_event_cb_with_user_data(record->obj, lua_lvgl_obj_delete_event_cb, record);
            }
            record_mark_invalid_locked(record);
        }
    }
}

int lua_lvgl_delete(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_obj_record_t *record = ud->record;
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_state_lock(lv);

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (lv->runtime_initialized &&
            record &&
            record->generation == lv->generation &&
            record->valid &&
            record->obj) {
        lv_obj_delete(record->obj);
        record_mark_invalid_locked(record);
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_clean(lua_State *L)
{
    return lua_lvgl_call_void_method(L, LUA_LVGL_OBJ_ANY, lv_obj_clean);
}

int lua_lvgl_set_flag(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *name = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TBOOLEAN);
    bool enabled = lua_toboolean(L, 3);
    lv_obj_flag_t flag;
    lv_obj_t *obj;

    if (lua_lvgl_parse_flag_name(name, &flag) != ESP_OK) {
        return luaL_error(L, "lvgl unknown flag '%s'", name);
    }
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    if (enabled) {
        lv_obj_add_flag(obj, flag);
    } else {
        lv_obj_remove_flag(obj, flag);
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_flags(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_flags_spec_t spec;
    lv_obj_t *obj;

    lua_lvgl_parse_flags_table(L, 2, &spec);
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    if (spec.set_mask) {
        lv_obj_add_flag(obj, spec.set_mask);
    }
    if (spec.clear_mask) {
        lv_obj_remove_flag(obj, spec.clear_mask);
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_has_flag(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *name = luaL_checkstring(L, 2);
    lv_obj_flag_t flag;
    lv_obj_t *obj;
    bool has;

    if (lua_lvgl_parse_flag_name(name, &flag) != ESP_OK) {
        return luaL_error(L, "lvgl unknown flag '%s'", name);
    }
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    has = lv_obj_has_flag(obj, flag);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, has);
    return 1;
}

int lua_lvgl_set_state(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *name = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TBOOLEAN);
    bool enabled = lua_toboolean(L, 3);
    lv_state_t state;
    lv_obj_t *obj;

    if (lua_lvgl_parse_state_name(name, &state) != ESP_OK) {
        return luaL_error(L, "lvgl unknown state '%s'", name);
    }
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    if (enabled) {
        lv_obj_add_state(obj, state);
    } else {
        lv_obj_remove_state(obj, state);
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_states(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_lvgl_states_spec_t spec;
    lv_obj_t *obj;

    lua_lvgl_parse_states_table(L, 2, &spec);
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    if (spec.set_mask) {
        lv_obj_add_state(obj, spec.set_mask);
    }
    if (spec.clear_mask) {
        lv_obj_remove_state(obj, spec.clear_mask);
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_has_state(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *name = luaL_checkstring(L, 2);
    lv_state_t state;
    lv_obj_t *obj;
    bool has;

    if (lua_lvgl_parse_state_name(name, &state) != ESP_OK) {
        return luaL_error(L, "lvgl unknown state '%s'", name);
    }
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    has = lv_obj_has_state(obj, state);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, has);
    return 1;
}

int lua_lvgl_move_foreground(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    if (!lv_obj_get_parent(obj)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl move_foreground requires a child object");
    }
    lv_obj_move_foreground(obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_move_background(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);

    if (!lv_obj_get_parent(obj)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl move_background requires a child object");
    }
    lv_obj_move_background(obj);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_move_to_index(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    int index = (int)luaL_checkinteger(L, 2);
    lv_obj_t *obj;

    luaL_argcheck(L, index >= 1, 2, "index must be 1-based and positive");
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    if (!lv_obj_get_parent(obj)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl move_to_index requires a child object");
    }
    lv_obj_move_to_index(obj, index - 1);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_set_ext_click_area(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer size = luaL_checkinteger(L, 2);
    lv_obj_t *obj;

    luaL_argcheck(L, size >= 0 && size <= LV_COORD_MAX, 2, "ext_click_area must be a non-negative integer");
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lv_obj_set_ext_click_area(obj, (int32_t)size);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

static lua_lvgl_obj_type_t infer_native_type(const lua_lvgl_state_t *lv, const lv_obj_t *obj)
{
    lua_lvgl_obj_record_t *r = lua_lvgl_find_record_locked(lv, obj);
    if (r) {
        return r->type;
    }
    if (lv_obj_check_type(obj, &lv_label_class)) {
        return LUA_LVGL_OBJ_LABEL;
    }
    if (lv_obj_check_type(obj, &lv_button_class)) {
        return LUA_LVGL_OBJ_BUTTON;
    }
    return LUA_LVGL_OBJ_GENERIC;
}

int lua_lvgl_get_parent(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    lv_obj_t *parent = lv_obj_get_parent(obj);

    if (!parent) {
        lua_lvgl_unlock(L);
        lua_pushnil(L);
        return 1;
    }
    lua_lvgl_obj_type_t type = infer_native_type(lua_lvgl_state(L), parent);
    if (!lua_lvgl_push_obj_ex(L, parent, type, false)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_get_child_count(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    uint32_t count = lv_obj_get_child_count(obj);

    lua_lvgl_unlock(L);
    lua_pushinteger(L, (lua_Integer)count);
    return 1;
}

int lua_lvgl_get_child(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer index = luaL_checkinteger(L, 2);
    lv_obj_t *obj;
    lv_obj_t *child;

    luaL_argcheck(L, index != 0, 2, "index cannot be 0");
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_ANY);
    uint32_t count = lv_obj_get_child_count(obj);
    int64_t zero_idx = index > 0 ? (int64_t)index - 1 : (int64_t)count + (int64_t)index;
    if (zero_idx < 0 || zero_idx >= (int64_t)count) {
        lua_lvgl_unlock(L);
        lua_pushnil(L);
        return 1;
    }
    child = lv_obj_get_child(obj, (int32_t)zero_idx);
    if (!child) {
        lua_lvgl_unlock(L);
        lua_pushnil(L);
        return 1;
    }
    lua_lvgl_obj_type_t type = infer_native_type(lua_lvgl_state(L), child);
    if (!lua_lvgl_push_obj_ex(L, child, type, false)) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl object record allocation failed");
    }
    lua_lvgl_unlock(L);
    return 1;
}

int lua_lvgl_obj_gc(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = (lua_lvgl_obj_ud_t *)lua_touserdata(L, 1);

    if (ud && ud->record) {
        lua_lvgl_obj_record_t *record = ud->record;
        ud->record = NULL;
        /* Never lock in GC; record resources were already released under lock when deleted. */
        lua_lvgl_record_unref(record);
    }
    return 0;
}
