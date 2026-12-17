/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lua_hw.h"
#include "claw_lua_internal.h"
#include "claw_lua_module.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "lauxlib.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "claw_lua_hw";

claw_hw_registry_handle_t claw_lua_hw_get_registry(lua_State *L)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    return runtime && !claw_lua_vm_cleaning(L) ? claw_lua_runtime_config(runtime)->hw_registry : NULL;
}

esp_err_t claw_lua_hw_claim(lua_State *L, claw_lua_hw_lease_t *lease, const char *owner, const char *const *keys, size_t count)
{
    if (!lease || lease->id != CLAW_HW_CLAIM_INVALID) {
        return ESP_ERR_INVALID_STATE;
    }
    lease->registry = claw_lua_hw_get_registry(L);
    if (!lease->registry) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!owner || !owner[0]) {
        const char *tag = claw_lua_current_owner_tag();
        owner = (tag && tag[0]) ? tag : "lua";
    }
    const claw_hw_claim_config_t config = { .owner = owner, .resources = keys, .resource_count = count };
    return claw_hw_registry_claim(lease->registry, &config, &lease->id);
}

esp_err_t claw_lua_hw_release(claw_lua_hw_lease_t *lease)
{
    if (!lease) {
        return ESP_OK;
    }
    if (!lease->id) {
        lease->registry = NULL;
        return ESP_OK;
    }
    esp_err_t err = claw_hw_registry_release(lease->registry, lease->id);
    if (err == ESP_OK) {
        lease->id = CLAW_HW_CLAIM_INVALID;
        lease->registry = NULL;
    }
    return err;
}

esp_err_t claw_lua_hw_claim_gpio(lua_State *L, claw_lua_hw_lease_t *lease, const char *owner, int gpio)
{
    char key[CLAW_HW_KEY_SIZE];
    const char *keys[] = { claw_hw_key_gpio(key, sizeof(key), gpio) };
    if (!keys[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    return claw_lua_hw_claim(L, lease, owner, keys, 1);
}

/* Serialize timer-backed SDK objects with their ESP_TIMER_TASK callbacks. */
struct claw_lua_hw_dispatch_t {
    SemaphoreHandle_t lock;
    esp_timer_handle_t timer;
    StaticSemaphore_t done_buffer;
    SemaphoreHandle_t done;
    esp_err_t (*operation)(void *);
    void *arg;
    esp_err_t result;
};

static void claw_lua_hw_timer_dispatch(void *arg)
{
    claw_lua_hw_dispatch_handle_t handle = arg;
    handle->result = handle->operation(handle->arg);
    xSemaphoreGive(handle->done);
}

esp_err_t claw_lua_hw_dispatch_create(claw_lua_hw_dispatch_handle_t *out)
{
    *out = NULL;
    claw_lua_hw_dispatch_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    handle->lock = xSemaphoreCreateMutex();
    if (!handle->lock) {
        free(handle);
        return ESP_ERR_NO_MEM;
    }
    handle->done = xSemaphoreCreateBinaryStatic(&handle->done_buffer);
    const esp_timer_create_args_t config = {
        .callback = claw_lua_hw_timer_dispatch, .arg = handle,
        .dispatch_method = ESP_TIMER_TASK, .name = "lua_hw_op",
    };
    esp_err_t err = esp_timer_create(&config, &handle->timer);
    if (err != ESP_OK) {
        vSemaphoreDelete(handle->done);
        vSemaphoreDelete(handle->lock);
        free(handle);
        return err;
    }
    *out = handle;
    return ESP_OK;
}

void claw_lua_hw_dispatch_delete(claw_lua_hw_dispatch_handle_t handle)
{
    if (!handle) {
        return;
    }
    // Runtime deletion is allowed only after every VM and cleanup has exited.
    esp_timer_delete(handle->timer);
    vSemaphoreDelete(handle->done);
    vSemaphoreDelete(handle->lock);
    free(handle);
}

esp_err_t claw_lua_hw_timer_call(esp_err_t (*operation)(void *), void *arg)
{
    claw_lua_hw_dispatch_handle_t handle = claw_lua_runtime_hw_dispatch(claw_lua_current_runtime());
    if (!operation || !handle) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(handle->lock, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->operation = operation;
    handle->arg = arg;
    esp_err_t err = esp_timer_start_once(handle->timer, 1);
    if (err == ESP_OK) {
        xSemaphoreTake(handle->done, portMAX_DELAY);
        err = handle->result;
    }
    handle->arg = NULL;
    xSemaphoreGive(handle->lock);
    return err;
}

lua_Integer claw_lua_hw_check_int_range(lua_State *L, int idx, lua_Integer min, lua_Integer max, const char *what)
{
    lua_Integer value = luaL_checkinteger(L, idx);
    if (value < min || value > max) {
        luaL_error(L, "%s out of range (%lld..%lld)", what ? what : "value", (long long)min, (long long)max);
    }
    return value;
}

bool claw_lua_hw_opt_bool_field(lua_State *L, int table_idx, const char *name, bool default_val)
{
    bool value = default_val;
    lua_getfield(L, table_idx, name);
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TBOOLEAN) {
            lua_pop(L, 1);
            luaL_error(L, "option '%s' must be a boolean", name);
        }
        value = lua_toboolean(L, -1) != 0;
    }
    lua_pop(L, 1);
    return value;
}

double claw_lua_hw_opt_finite_range(lua_State *L, int table_idx, const char *name,
                                    double default_val, double min, double max)
{
    double value = default_val;
    lua_getfield(L, table_idx, name);
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TNUMBER) {
            lua_pop(L, 1);
            luaL_error(L, "option '%s' must be a number", name);
        }
        value = lua_tonumber(L, -1);
        if (!isfinite(value) || value < min || value > max) {
            lua_pop(L, 1);
            luaL_error(L, "option '%s' must be finite and between %.1f and %.1f", name, min, max);
        }
    }
    lua_pop(L, 1);
    return value;
}

void claw_lua_hw_check_table_keys(lua_State *L, int table_idx, const char *const *allowed_keys, const char *what)
{
    int abs_idx = lua_absindex(L, table_idx);
    lua_pushnil(L);
    while (lua_next(L, abs_idx) != 0) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            lua_pop(L, 2);
            luaL_error(L, "%s: option keys must be strings", what ? what : "options");
        }
        const char *key = lua_tostring(L, -2);
        bool allowed = false;
        if (allowed_keys) {
            for (size_t i = 0; allowed_keys[i]; ++i) {
                if (strcmp(key, allowed_keys[i]) == 0) {
                    allowed = true;
                    break;
                }
            }
        }
        if (!allowed) {
            /* Keep key rooted on stack while formatting error so GC cannot collect it. */
            luaL_error(L, "%s: unknown option '%s'", what ? what : "options", key);
        }
        lua_pop(L, 1);
    }
}

void claw_lua_hw_check_err(lua_State *L, esp_err_t err, const char *op)
{
    if (err != ESP_OK) {
        luaL_error(L, "%s failed: %s", op ? op : "hw", esp_err_to_name(err));
    }
}

static void hw_guard_release(claw_lua_guard_t *guard)
{
    claw_lua_hw_handle_t *h = (claw_lua_hw_handle_t *)((char *)guard - offsetof(claw_lua_hw_handle_t, guard));
    if (h && !h->closing && h->destroy) {
        esp_err_t err = h->destroy(h);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "%s guard cleanup failed: %s", h->mt_name ? h->mt_name : "hw", esp_err_to_name(err));
        }
    }
}

static int hw_handle_close(lua_State *L)
{
    const char *mt_name = lua_tostring(L, lua_upvalueindex(1));
    claw_lua_hw_handle_t *h = (claw_lua_hw_handle_t *)luaL_checkudata(L, 1, mt_name);
    if (h && !h->closing && h->destroy) {
        esp_err_t err = h->destroy(h);
        claw_lua_hw_check_err(L, err, mt_name);
    }
    return 0;
}

static int hw_handle_gc(lua_State *L)
{
    const char *mt_name = lua_tostring(L, lua_upvalueindex(1));
    claw_lua_hw_handle_t *h = (claw_lua_hw_handle_t *)luaL_testudata(L, 1, mt_name);
    if (h && !h->closing && h->destroy) {
        esp_err_t err = h->destroy(h);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "%s gc cleanup failed: %s", mt_name ? mt_name : "hw", esp_err_to_name(err));
        }
    }
    return 0;
}

void claw_lua_hw_handle_init(lua_State *L, claw_lua_hw_handle_t *h, const char *mt_name,
                             claw_lua_hw_destroy_fn_t destroy)
{
    if (!h) {
        return;
    }
    memset(&h->guard, 0, sizeof(h->guard));
    h->destroy = destroy;
    h->mt_name = mt_name;
    h->closing = false;
    if (L && mt_name) {
        luaL_setmetatable(L, mt_name);
    }
}

void claw_lua_hw_handle_attach(lua_State *L, claw_lua_hw_handle_t *h)
{
    if (L && h) {
        claw_lua_guard_attach(L, &h->guard, h->mt_name, hw_guard_release);
    }
}

void *claw_lua_hw_check_handle(lua_State *L, int idx, const char *mt_name)
{
    claw_lua_hw_handle_t *h = (claw_lua_hw_handle_t *)luaL_checkudata(L, idx, mt_name);
    if (!h || h->closing) {
        luaL_error(L, "%s: closed handle", mt_name ? mt_name : "hw");
    }
    return h;
}

static void hw_register_mt_common(lua_State *L, const char *mt_name, const luaL_Reg *methods,
                                  bool with_lifecycle, const claw_lua_wait_adapter_t *wait_adapter)
{
    static const luaL_Reg s_meta[] = {
        {"__gc", hw_handle_gc},
        {"__close", hw_handle_close},
        {"close", hw_handle_close},
        {NULL, NULL}
    };
    luaL_newmetatable(L, mt_name);
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");
    if (methods) {
        luaL_setfuncs(L, methods, 0);
    }
    if (with_lifecycle) {
        lua_pushstring(L, mt_name);
        luaL_setfuncs(L, s_meta, 1);
    }
    if (wait_adapter) {
        claw_lua_wait_register_metatable(L, -1, wait_adapter);
    }
    lua_pop(L, 1);
}

void claw_lua_hw_register_metatable(lua_State *L, const char *mt_name, const luaL_Reg *methods,
                                    const claw_lua_wait_adapter_t *wait_adapter)
{
    hw_register_mt_common(L, mt_name, methods, false, wait_adapter);
}

void claw_lua_hw_register_handle_mt(lua_State *L, const char *mt_name, const luaL_Reg *methods,
                                    const claw_lua_wait_adapter_t *wait_adapter)
{
    hw_register_mt_common(L, mt_name, methods, true, wait_adapter);
}

lua_Integer claw_lua_hw_opt_int_field(lua_State *L, int table_idx, const char *name,
                                      lua_Integer default_val, lua_Integer min, lua_Integer max)
{
    lua_Integer value = default_val;
    lua_getfield(L, table_idx, name);
    if (!lua_isnil(L, -1)) {
        value = claw_lua_hw_check_int_range(L, -1, min, max, name);
    }
    lua_pop(L, 1);
    return value;
}

int claw_lua_hw_opt_enum_field(lua_State *L, int table_idx, const char *name,
                               const char *const *names, int default_idx)
{
    lua_getfield(L, table_idx, name);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return default_idx;
    }
    if (lua_type(L, -1) != LUA_TSTRING) {
        lua_pop(L, 1);
        luaL_error(L, "option '%s' must be a string", name);
    }
    const char *val = lua_tostring(L, -1);
    if (names) {
        for (int i = 0; names[i]; ++i) {
            if (strcmp(val, names[i]) == 0) {
                lua_pop(L, 1);
                return i;
            }
        }
    }
    /* Keep val on stack so luaL_error can read it safely. */
    return luaL_error(L, "invalid %s '%s'", name, val);
}

double claw_lua_hw_check_finite_range(lua_State *L, int idx, double min, double max, const char *what)
{
    double value = luaL_checknumber(L, idx);
    if (!isfinite(value) || value < min || value > max) {
        luaL_error(L, "%s must be finite and between %.1f and %.1f", what ? what : "value", min, max);
    }
    return value;
}

bool claw_lua_hw_wait_event(lua_State *L, claw_lua_event_queue_handle_t queue, int timeout_idx, void *out_item)
{
    if (!queue) {
        luaL_error(L, "events not enabled");
    }
    lua_Integer timeout = lua_isnoneornil(L, timeout_idx)
                          ? 1000
                          : claw_lua_hw_check_int_range(L, timeout_idx, 0, INT32_MAX, "timeout_ms");
    if (claw_lua_event_queue_pop(queue, out_item)) {
        return true;
    }
    if (timeout == 0) {
        claw_lua_runtime_check_interrupt(L);
        lua_pushnil(L);
        lua_pushliteral(L, "timeout");
        return false;
    }
    claw_lua_wait_source_t src = claw_lua_event_queue_source(queue);
    claw_lua_wait_result_t res = claw_lua_wait_one_try(L, &src, (uint32_t)timeout);
    if (res == CLAW_LUA_WAIT_STOPPED) {
        claw_lua_runtime_check_interrupt(L);
    }
    if (res != CLAW_LUA_WAIT_READY || !claw_lua_event_queue_pop(queue, out_item)) {
        lua_pushnil(L);
        lua_pushliteral(L, "timeout");
        return false;
    }
    return true;
}

const uint8_t *claw_lua_hw_parse_bytes(lua_State *L, int idx, size_t max_table_len, size_t *out_len)
{
    int type = lua_type(L, idx);
    if (type == LUA_TSTRING) {
        return (const uint8_t *)lua_tolstring(L, idx, out_len);
    }
    if (type == LUA_TTABLE) {
        lua_Integer n = luaL_len(L, idx);
        if (n < 0 || (uint64_t)n > max_table_len) {
            luaL_error(L, "byte table length must be 0-%d", (int)max_table_len);
        }
        uint8_t *tmp = (uint8_t *)lua_newuserdata(L, (size_t)(n > 0 ? n : 1));
        for (lua_Integer i = 0; i < n; i++) {
            lua_rawgeti(L, idx, i + 1);
            lua_Integer byte = claw_lua_hw_check_int_range(L, -1, 0, 0xFF, "byte");
            tmp[i] = (uint8_t)byte;
            lua_pop(L, 1);
        }
        *out_len = (size_t)n;
        return tmp;
    }
    luaL_error(L, "expected string or byte table");
    return NULL;
}

SemaphoreHandle_t claw_lua_hw_once_mutex(claw_lua_hw_once_mutex_t *once)
{
    if (!once) {
        return NULL;
    }
    if (__atomic_load_n(&once->state, __ATOMIC_ACQUIRE) == 2) {
        return once->handle;
    }
    int expected = 0;
    if (__atomic_compare_exchange_n(&once->state, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        once->handle = xSemaphoreCreateMutexStatic(&once->buf);
        __atomic_store_n(&once->state, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&once->state, __ATOMIC_ACQUIRE) != 2) {
            taskYIELD();
        }
    }
    return once->handle;
}
