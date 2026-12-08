/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_time.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "lauxlib.h"

#define TIME_MODULE_NAME "time"
#define TIME_PERIODIC_MT "time.periodic"
#define TIME_TIMER_MT "time.timer"
#define TIME_SYNC_POLL_MS 100
#define TIME_SLEEP_US_MAX 1000000
#define TIME_SYNC_WAIT_MAX_MS 600000

// Instance state shared by all VMs of one runtime; immutable after registration.
typedef struct {
    lua_module_time_config_t config;
} time_context_t;

typedef struct {
    int64_t next_deadline_us;
    int64_t period_us;
} time_periodic_t;

typedef struct {
    int64_t deadline_us;
    int64_t duration_us;
} time_timer_t;

static time_context_t *time_context(lua_State *L)
{
    return claw_lua_module_context(L, TIME_MODULE_NAME);
}

static uint64_t time_now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static int time_millis(lua_State *L)
{
    // Wraps with the Lua integer width; subtract readings instead of comparing them.
    lua_pushinteger(L, (lua_Integer)(lua_Unsigned)time_now_ms());
    return 1;
}

static int time_elapsed_ms(lua_State *L)
{
    lua_Unsigned start = (lua_Unsigned)luaL_checkinteger(L, 1);
    lua_pushinteger(L, (lua_Integer)((lua_Unsigned)time_now_ms() - start));
    return 1;
}

static int time_sleep_ms(lua_State *L)
{
    lua_Integer ms = luaL_checkinteger(L, 1);
    uint32_t wait_ms = ms <= 0 ? 0 : (uint64_t)ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
    claw_lua_sleep_ms(L, wait_ms);
    return 0;
}

static int time_sleep_us(lua_State *L)
{
    lua_Integer us = luaL_checkinteger(L, 1);
    luaL_argcheck(L, us <= TIME_SLEEP_US_MAX, 1, "sleep_us supports 0..1000000; use sleep_ms for longer waits");
    // Busy-wait, so keep it for short hardware timings only.
    esp_rom_delay_us(us > 0 ? (uint32_t)us : 0);
    return 0;
}

static bool time_periodic_ready(void *ctx)
{
    const time_periodic_t *periodic = ctx;
    return esp_timer_get_time() >= periodic->next_deadline_us;
}

static int64_t time_periodic_deadline(void *ctx)
{
    const time_periodic_t *periodic = ctx;
    return periodic->next_deadline_us;
}

static const claw_lua_wait_ops_t s_periodic_wait_ops = {
    .ready = time_periodic_ready,
    .next_deadline_us = time_periodic_deadline,
};

static bool time_periodic_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    time_periodic_t *periodic = luaL_testudata(L, index, TIME_PERIODIC_MT);
    if (!periodic) {
        return false;
    }
    out->ops = &s_periodic_wait_ops;
    out->ctx = periodic;
    return true;
}

static const claw_lua_wait_adapter_t s_periodic_wait_adapter = {
    .get_source = time_periodic_get_source,
};

static int time_periodic_wait(lua_State *L)
{
    time_periodic_t *periodic = luaL_checkudata(L, 1, TIME_PERIODIC_MT);
    bool delayed = esp_timer_get_time() < periodic->next_deadline_us;
    claw_lua_sleep_until(L, periodic->next_deadline_us);
    periodic->next_deadline_us += periodic->period_us;
    lua_pushboolean(L, delayed);
    return 1;
}

static int time_periodic_reset(lua_State *L)
{
    time_periodic_t *periodic = luaL_checkudata(L, 1, TIME_PERIODIC_MT);
    periodic->next_deadline_us = esp_timer_get_time() + periodic->period_us;
    return 0;
}

static int time_periodic(lua_State *L)
{
    lua_Integer period_ms = luaL_checkinteger(L, 1);
    luaL_argcheck(L, period_ms > 0 && (uint64_t)period_ms <= UINT32_MAX, 1, "period_ms must be positive");
    time_periodic_t *periodic = lua_newuserdatauv(L, sizeof(*periodic), 0);
    periodic->period_us = (int64_t)period_ms * 1000;
    periodic->next_deadline_us = esp_timer_get_time() + periodic->period_us;
    luaL_setmetatable(L, TIME_PERIODIC_MT);
    return 1;
}

static bool time_timer_ready(void *ctx)
{
    const time_timer_t *timer = ctx;
    return esp_timer_get_time() >= timer->deadline_us;
}

static int64_t time_timer_deadline(void *ctx)
{
    const time_timer_t *timer = ctx;
    return timer->deadline_us;
}

static const claw_lua_wait_ops_t s_timer_wait_ops = {
    .ready = time_timer_ready,
    .next_deadline_us = time_timer_deadline,
};

static bool time_timer_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    time_timer_t *timer = luaL_testudata(L, index, TIME_TIMER_MT);
    if (!timer) {
        return false;
    }
    out->ops = &s_timer_wait_ops;
    out->ctx = timer;
    return true;
}

static const claw_lua_wait_adapter_t s_timer_wait_adapter = {
    .get_source = time_timer_get_source,
};

static int time_timer_wait(lua_State *L)
{
    time_timer_t *timer = luaL_checkudata(L, 1, TIME_TIMER_MT);
    bool delayed = esp_timer_get_time() < timer->deadline_us;
    claw_lua_sleep_until(L, timer->deadline_us);
    lua_pushboolean(L, delayed);
    return 1;
}

static int time_timer_reset(lua_State *L)
{
    time_timer_t *timer = luaL_checkudata(L, 1, TIME_TIMER_MT);
    if (!lua_isnoneornil(L, 2)) {
        lua_Integer ms = luaL_checkinteger(L, 2);
        luaL_argcheck(L, ms >= 0 && (uint64_t)ms <= UINT32_MAX, 2, "delay_ms must be nonnegative");
        timer->duration_us = (int64_t)ms * 1000;
    }
    timer->deadline_us = esp_timer_get_time() + timer->duration_us;
    return 0;
}

static int time_timer(lua_State *L)
{
    lua_Integer delay_ms = luaL_checkinteger(L, 1);
    luaL_argcheck(L, delay_ms >= 0 && (uint64_t)delay_ms <= UINT32_MAX, 1, "delay_ms must be nonnegative");
    time_timer_t *timer = lua_newuserdatauv(L, sizeof(*timer), 0);
    timer->duration_us = (int64_t)delay_ms * 1000;
    timer->deadline_us = esp_timer_get_time() + timer->duration_us;
    luaL_setmetatable(L, TIME_TIMER_MT);
    return 1;
}

static const char *time_sync_state_name(claw_time_sync_state_t state)
{
    switch (state) {
    case CLAW_TIME_SYNC_STATE_WAITING_NETWORK:
        return "waiting_network";
    case CLAW_TIME_SYNC_STATE_SYNCING:
        return "syncing";
    case CLAW_TIME_SYNC_STATE_RETRY_WAIT:
        return "retry_wait";
    case CLAW_TIME_SYNC_STATE_IDLE:
    default:
        return "idle";
    }
}

// Returns false when the service is disabled.
static bool time_sync_status(const time_context_t *context, claw_time_sync_status_t *status)
{
    claw_time_sync_handle_t service = claw_service_ref_acquire(context->config.time_sync);
    if (!service) {
        return false;
    }
    esp_err_t err = claw_time_sync_get_status(service, status);
    claw_service_ref_release(context->config.time_sync);
    return err == ESP_OK;
}

static void time_set_count(lua_State *L, const char *field, uint64_t value)
{
    if (value <= (uint64_t)LUA_MAXINTEGER) {
        lua_pushinteger(L, (lua_Integer)value);
    } else {
        lua_pushnumber(L, (lua_Number)value);
    }
    lua_setfield(L, -2, field);
}

static void time_set_text(lua_State *L, const char *field, const char *value)
{
    lua_pushstring(L, value);
    lua_setfield(L, -2, field);
}

static int time_clock(lua_State *L)
{
    const time_context_t *context = time_context(L);
    const char *timezone = getenv("TZ");
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, claw_time_sync_is_valid());
    lua_setfield(L, -2, "valid");
    if (timezone && timezone[0]) {
        time_set_text(L, "timezone", timezone);
    }
    if (context && context->config.time_sync) {
        claw_time_sync_status_t status = {0};
        lua_createtable(L, 0, 4);
        if (!time_sync_status(context, &status)) {
            time_set_text(L, "state", "disabled");
        } else {
            time_set_text(L, "state", time_sync_state_name(status.state));
            time_set_count(L, "attempts", status.attempts);
            if (status.last_sync > 0) {
                time_set_count(L, "last_sync", (uint64_t)status.last_sync);
            }
            if (status.last_error != ESP_OK) {
                time_set_text(L, "last_error", esp_err_to_name(status.last_error));
            }
        }
        lua_setfield(L, -2, "sync");
    }
    return 1;
}

// Optional {wait_ms = n}; returns false when no wait was requested.
static bool time_sync_wait_option(lua_State *L, uint32_t *wait_ms)
{
    if (lua_isnoneornil(L, 1)) {
        return false;
    }
    luaL_checktype(L, 1, LUA_TTABLE);
    if (lua_getfield(L, 1, "wait_ms") == LUA_TNIL) {
        lua_pop(L, 1);
        return false;
    }
    int valid = 0;
    lua_Integer value = lua_tointegerx(L, -1, &valid);
    luaL_argcheck(L, valid && value >= 0 && value <= TIME_SYNC_WAIT_MAX_MS, 1, "wait_ms must be an integer in 0..600000");
    lua_pop(L, 1);
    *wait_ms = (uint32_t)value;
    return true;
}

static int time_sync(lua_State *L)
{
    const time_context_t *context = time_context(L);
    uint32_t wait_ms = 0;
    bool wait = time_sync_wait_option(L, &wait_ms);
    uint32_t target = 0;
    claw_time_sync_handle_t service = claw_service_ref_acquire(context->config.time_sync);
    if (!service) {
        return claw_lua_module_error(L, "disabled", "time synchronization is disabled");
    }
    esp_err_t err = claw_time_sync_request(service, &target);
    claw_service_ref_release(context->config.time_sync);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "unavailable", esp_err_to_name(err));
    }
    if (!wait) {
        lua_pushboolean(L, true);
        return 1;
    }
    // Leases are taken per poll so a settings change can drain borrowers while this job waits.
    int64_t deadline = esp_timer_get_time() + (int64_t)claw_lua_runtime_remaining_ms(L, wait_ms) * 1000;
    while (true) {
        claw_lua_runtime_check_interrupt(L);
        claw_time_sync_status_t status = {0};
        if (!time_sync_status(context, &status)) {
            return claw_lua_module_error(L, "disabled", "time synchronization was disabled");
        }
        if ((int32_t)(status.attempts - target) >= 0) {
            // Any success started after the request satisfies it, even if a later attempt already failed.
            if (status.last_sync > 0 && (int32_t)(status.last_success_attempt - target) >= 0) {
                lua_pushboolean(L, true);
                return 1;
            }
            return claw_lua_module_error(L, "sync_failed", esp_err_to_name(status.last_error));
        }
        int64_t remaining_ms = (deadline - esp_timer_get_time()) / 1000;
        if (remaining_ms <= 0) {
            return claw_lua_module_error(L, "timeout", "time synchronization did not finish in time");
        }
        claw_lua_sleep_ms(L, remaining_ms < TIME_SYNC_POLL_MS ? (uint32_t)remaining_ms : TIME_SYNC_POLL_MS);
    }
}

int luaopen_time(lua_State *L)
{
    static const luaL_Reg periodic_methods[] = {
        {"wait", time_periodic_wait},
        {"reset", time_periodic_reset},
        {NULL, NULL},
    };
    static const luaL_Reg timer_methods[] = {
        {"wait", time_timer_wait},
        {"reset", time_timer_reset},
        {NULL, NULL},
    };
    static const luaL_Reg funcs[] = {
        {"millis", time_millis},
        {"elapsed_ms", time_elapsed_ms},
        {"sleep_ms", time_sleep_ms},
        {"sleep_us", time_sleep_us},
        {"periodic", time_periodic},
        {"timer", time_timer},
        {"clock", time_clock},
        {NULL, NULL},
    };
    if (luaL_newmetatable(L, TIME_PERIODIC_MT)) {
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        luaL_newlib(L, periodic_methods);
        lua_setfield(L, -2, "__index");
        claw_lua_wait_register_metatable(L, -1, &s_periodic_wait_adapter);
    }
    lua_pop(L, 1);
    if (luaL_newmetatable(L, TIME_TIMER_MT)) {
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        luaL_newlib(L, timer_methods);
        lua_setfield(L, -2, "__index");
        claw_lua_wait_register_metatable(L, -1, &s_timer_wait_adapter);
    }
    lua_pop(L, 1);
    luaL_newlib(L, funcs);
    const time_context_t *context = time_context(L);
    if (context && context->config.time_sync) {
        lua_pushcfunction(L, time_sync);
        lua_setfield(L, -2, "sync");
    }
    return 1;
}

esp_err_t lua_module_time_register(claw_lua_runtime_handle_t runtime, const lua_module_time_config_t *config)
{
    time_context_t *context = calloc(1, sizeof(*context));
    if (!context) {
        return ESP_ERR_NO_MEM;
    }
    if (config) {
        context->config = *config;
    }
    esp_err_t err = claw_lua_runtime_register_module(runtime, TIME_MODULE_NAME, luaopen_time, context, free);
    if (err != ESP_OK) {
        free(context);
    }
    return err;
}

static esp_err_t lua_module_time_install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_time_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_time_desc = {
    .id = TIME_MODULE_NAME, .install = lua_module_time_install,
};
