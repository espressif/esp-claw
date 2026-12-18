/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_knob.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "lauxlib.h"
#include "iot_knob.h"
#include "claw_lua_module.h"
#include "claw_lua_hw.h"
#include "claw_lua_wait.h"

#define KNOB_MAX_HANDLES 4
#define KNOB_EVENT_QUEUE_SIZE 32
#define KNOB_HANDLE_METATABLE "lua_knob_handle"

static const char *TAG = "lua_knob";
static const char s_knobs_key;
static const char *const s_event_names[KNOB_EVENT_MAX] = {"left", "right", "h_lim", "l_lim", "zero"};

typedef struct {
    knob_event_t event;
    int count;
} knob_event_item_t;

typedef struct {
    knob_handle_t handle;
    claw_lua_event_queue_handle_t queue;
    claw_lua_hw_lease_t lease;
    claw_lua_guard_t guard;
    lua_State *state;
    int refs[KNOB_EVENT_MAX];
    knob_config_t config;
} knob_lua_handle_t;

static int push_knobs(lua_State *L)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_knobs_key);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_newtable(L);
        lua_pushliteral(L, "k");
        lua_setfield(L, -2, "__mode");
        lua_setmetatable(L, -2);
        lua_pushvalue(L, -1);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &s_knobs_key);
    }
    return lua_gettop(L);
}

static knob_event_t event_from_str(const char *name)
{
    for (int i = 0; i < KNOB_EVENT_MAX; ++i) {
        if (!strcmp(name, s_event_names[i])) {
            return i;
        }
    }
    return KNOB_EVENT_MAX;
}

static knob_lua_handle_t *check_knob(lua_State *L)
{
    knob_lua_handle_t *ud = luaL_checkudata(L, 1, KNOB_HANDLE_METATABLE);
    if (!ud->handle) {
        luaL_error(L, "knob handle is closed");
    }
    return ud;
}

static void knob_event_cb(void *handle, void *arg)
{
    knob_lua_handle_t *ud = arg;
    const knob_event_item_t event = {.event = iot_knob_get_event(handle), .count = iot_knob_get_count_value(handle)};
    if (!claw_lua_event_queue_push(ud->queue, &event)) {
        ESP_LOGW(TAG, "Event queue full");
    }
}

/* Vendor global lists and callbacks are accessed only from ESP_TIMER_TASK. */
static esp_err_t create_knob(void *arg)
{
    knob_lua_handle_t *ud = arg;
    ud->handle = iot_knob_create(&ud->config);
    if (!ud->handle) {
        return ESP_FAIL;
    }
    for (int i = 0; i < KNOB_EVENT_MAX; ++i) {
        esp_err_t err = iot_knob_register_cb(ud->handle, i, knob_event_cb, ud);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t delete_knob(void *arg)
{
    knob_lua_handle_t *ud = arg;
    esp_err_t err = iot_knob_delete(ud->handle);
    if (err == ESP_OK) {
        ud->handle = NULL;
    }
    return err;
}

static esp_err_t close_knob(knob_lua_handle_t *ud)
{
    claw_lua_guard_detach(&ud->guard);
    if (ud->handle) {
        esp_err_t err = claw_lua_hw_timer_call(delete_knob, ud);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Knob close failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    if (ud->queue) {
        claw_lua_event_queue_delete(ud->queue);
        ud->queue = NULL;
    }
    for (int i = 0; i < KNOB_EVENT_MAX; ++i) {
        if (ud->refs[i] != LUA_NOREF) {
            luaL_unref(ud->state, LUA_REGISTRYINDEX, ud->refs[i]);
            ud->refs[i] = LUA_NOREF;
        }
    }
    return claw_lua_hw_release(&ud->lease);
}

static void knob_guard_release(claw_lua_guard_t *guard)
{
    knob_lua_handle_t *ud = (knob_lua_handle_t *)((char *)guard - offsetof(knob_lua_handle_t, guard));
    (void)close_knob(ud);
}

static int lua_knob_gc(lua_State *L)
{
    knob_lua_handle_t *ud = luaL_testudata(L, 1, KNOB_HANDLE_METATABLE);
    if (ud) {
        (void)close_knob(ud);
    }
    return 0;
}

static int lua_knob_new(lua_State *L)
{
    lua_Integer gpio_a = luaL_checkinteger(L, 1);
    lua_Integer gpio_b = luaL_checkinteger(L, 2);
    int direction = luaL_optinteger(L, 3, 0);
    if (gpio_a < 0 || gpio_a >= GPIO_NUM_MAX || gpio_b < 0 || gpio_b >= GPIO_NUM_MAX ||
            !GPIO_IS_VALID_GPIO(gpio_a) || !GPIO_IS_VALID_GPIO(gpio_b) || gpio_a == gpio_b || (direction != 0 && direction != 1)) {
        return luaL_error(L, "knob.new: invalid GPIO or direction");
    }
    int table = push_knobs(L);
    unsigned count = 0;
    lua_pushnil(L);
    while (lua_next(L, table)) {
        ++count;
        lua_pop(L, 1);
    }
    if (count >= KNOB_MAX_HANDLES) {
        return luaL_error(L, "too many knob handles");
    }
    knob_lua_handle_t *ud = lua_newuserdata(L, sizeof(*ud));
    memset(ud, 0, sizeof(*ud));
    for (int i = 0; i < KNOB_EVENT_MAX; ++i) {
        ud->refs[i] = LUA_NOREF;
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    ud->state = lua_tothread(L, -1);
    lua_pop(L, 1);
    ud->config = (knob_config_t) {
        .gpio_encoder_a = gpio_a, .gpio_encoder_b = gpio_b, .default_direction = direction
    };
    luaL_setmetatable(L, KNOB_HANDLE_METATABLE);
    char key_a[CLAW_HW_KEY_SIZE], key_b[CLAW_HW_KEY_SIZE];
    const char *keys[] = {claw_hw_key_gpio(key_a, sizeof(key_a), gpio_a), claw_hw_key_gpio(key_b, sizeof(key_b), gpio_b)};
    const char *owner = claw_lua_current_owner_tag();
    esp_err_t err = claw_lua_hw_claim(L, &ud->lease, owner ? owner : "lua/knob", keys, 2);
    if (err == ESP_OK) {
        const claw_lua_event_queue_config_t qcfg = {
            .capacity = KNOB_EVENT_QUEUE_SIZE,
            .item_size = sizeof(knob_event_item_t),
            .overflow = CLAW_LUA_EVENT_QUEUE_DROP_NEWEST,
            .kind = "knob.events",
        };
        err = claw_lua_event_queue_create(NULL, &qcfg, &ud->queue);
        if (err == ESP_OK) {
            err = claw_lua_hw_timer_call(create_knob, ud);
        }
    }
    if (err != ESP_OK) {
        (void)close_knob(ud);
        lua_pushnil(L);
        lua_pushfstring(L, "knob.new failed: %s", esp_err_to_name(err));
        return 2;
    }
    claw_lua_guard_attach(L, &ud->guard, "knob", knob_guard_release);
    lua_pushvalue(L, -1);
    lua_pushboolean(L, 1);
    lua_rawset(L, table);
    return 1;
}

static int lua_knob_close(lua_State *L)
{
    knob_lua_handle_t *ud = luaL_checkudata(L, 1, KNOB_HANDLE_METATABLE);
    esp_err_t err = close_knob(ud);
    if (err != ESP_OK) {
        lua_pushnil(L);
        lua_pushfstring(L, "knob.close failed: %s", esp_err_to_name(err));
        return 2;
    }
    push_knobs(L);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    lua_rawset(L, -3);
    lua_pop(L, 1);
    lua_pushboolean(L, 1);
    return 1;
}

typedef struct {
    knob_handle_t handle;
    int value;
    bool clear;
} knob_count_request_t;

static esp_err_t knob_count_op(void *arg)
{
    knob_count_request_t *request = arg;
    if (request->clear) {
        return iot_knob_clear_count_value(request->handle);
    }
    request->value = iot_knob_get_count_value(request->handle);
    return ESP_OK;
}

static int lua_knob_get_count(lua_State *L)
{
    knob_count_request_t request = {.handle = check_knob(L)->handle};
    esp_err_t err = claw_lua_hw_timer_call(knob_count_op, &request);
    if (err != ESP_OK) {
        return luaL_error(L, "knob.get_count failed: %s", esp_err_to_name(err));
    }
    lua_pushinteger(L, request.value);
    return 1;
}

static int lua_knob_clear_count(lua_State *L)
{
    knob_count_request_t request = {.handle = check_knob(L)->handle, .clear = true};
    esp_err_t err = claw_lua_hw_timer_call(knob_count_op, &request);
    if (err != ESP_OK) {
        return luaL_error(L, "knob.clear_count failed: %s", esp_err_to_name(err));
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_knob_on(lua_State *L)
{
    knob_lua_handle_t *ud = check_knob(L);
    knob_event_t event = event_from_str(luaL_checkstring(L, 2));
    luaL_checktype(L, 3, LUA_TFUNCTION);
    if (event == KNOB_EVENT_MAX) {
        return luaL_error(L, "unknown knob event");
    }
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    if (ud->refs[event] != LUA_NOREF) {
        luaL_unref(L, LUA_REGISTRYINDEX, ud->refs[event]);
    }
    ud->refs[event] = ref;
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_knob_off(lua_State *L)
{
    knob_lua_handle_t *ud = check_knob(L);
    const char *name = luaL_optstring(L, 2, NULL);
    knob_event_t event = name ? event_from_str(name) : KNOB_EVENT_MAX;
    if (name && event == KNOB_EVENT_MAX) {
        return luaL_error(L, "unknown knob event");
    }
    for (int i = 0; i < KNOB_EVENT_MAX; ++i) {
        if ((!name || i == event) && ud->refs[i] != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, ud->refs[i]);
            ud->refs[i] = LUA_NOREF;
        }
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_knob_dispatch(lua_State *L)
{
    lua_Integer timeout_ms = luaL_optinteger(L, 1, 0);
    luaL_argcheck(L, timeout_ms >= 0 && timeout_ms <= INT32_MAX, 1, "timeout_ms must be >= 0");
    int count = 0;
    int knobs = push_knobs(L);
    /* Callbacks may close or create knobs; iterate a stable Lua-owned snapshot. */
    lua_newtable(L);
    int snapshot = lua_gettop(L);
    int size = 0;
    claw_lua_wait_source_t sources[KNOB_MAX_HANDLES];
    size_t source_count = 0;
    lua_pushnil(L);
    while (lua_next(L, knobs)) {
        lua_pop(L, 1);
        lua_pushvalue(L, -1);
        knob_lua_handle_t *ud = lua_touserdata(L, -1);
        if (ud && ud->queue && source_count < KNOB_MAX_HANDLES) {
            sources[source_count++] = claw_lua_event_queue_source(ud->queue);
        }
        lua_rawseti(L, snapshot, ++size);
    }
    if (timeout_ms > 0 && source_count > 0) {
        (void)claw_lua_wait_any_try(L, sources, source_count, (uint32_t)timeout_ms, NULL);
    }
    for (int i = 1; i <= size && !claw_lua_runtime_stop_requested(L); ++i) {
        lua_rawgeti(L, snapshot, i);
        knob_lua_handle_t *ud = lua_touserdata(L, -1);
        knob_event_item_t event;
        while (!claw_lua_runtime_stop_requested(L) && ud->queue && claw_lua_event_queue_pop(ud->queue, &event)) {
            if ((unsigned)event.event >= KNOB_EVENT_MAX || ud->refs[event.event] == LUA_NOREF) {
                continue;
            }
            lua_rawgeti(L, LUA_REGISTRYINDEX, ud->refs[event.event]);
            lua_newtable(L);
            lua_pushstring(L, s_event_names[event.event]);
            lua_setfield(L, -2, "event");
            lua_pushinteger(L, event.count);
            lua_setfield(L, -2, "count");
            if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
                if (claw_lua_runtime_stop_requested(L)) {
                    lua_pop(L, 1);
                    break;
                }
                ESP_LOGW(TAG, "Knob callback failed: %s", lua_tostring(L, -1));
                lua_pop(L, 1);
            }
            ++count;
        }
        lua_pop(L, 1);
    }
    claw_lua_runtime_check_interrupt(L);
    lua_pushinteger(L, count);
    return 1;
}

static bool knob_wait_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    knob_lua_handle_t *ud = luaL_testudata(L, index, KNOB_HANDLE_METATABLE);
    if (!ud || !ud->handle || !ud->queue) {
        return false;
    }
    *out = claw_lua_event_queue_source(ud->queue);
    return out->ops != NULL;
}

static const claw_lua_wait_adapter_t s_knob_wait_adapter = {
    .get_source = knob_wait_get_source,
};

int luaopen_knob(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"new", lua_knob_new}, {"close", lua_knob_close}, {"get_count", lua_knob_get_count},
        {"clear_count", lua_knob_clear_count}, {"on", lua_knob_on}, {"off", lua_knob_off},
        {"dispatch", lua_knob_dispatch}, {NULL, NULL},
    };
    if (luaL_newmetatable(L, KNOB_HANDLE_METATABLE)) {
        lua_pushcfunction(L, lua_knob_gc);
        lua_setfield(L, -2, "__gc");
        claw_lua_wait_register_metatable(L, -1, &s_knob_wait_adapter);
    }
    lua_pop(L, 1);
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_knob_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "knob", luaopen_knob, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_knob_desc, "knob", lua_module_knob_register);
