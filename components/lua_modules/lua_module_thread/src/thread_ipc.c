/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Lua owns each reference before an operation that might allocate or raise.
#include "lua_module_thread.h"
#include "claw_lua_ipc.h"
#include "claw_lua_value.h"
#include "claw_lua_wait.h"
#include "esp_timer.h"
#include "lauxlib.h"
#include <stdlib.h>
#include <string.h>

#define IPC_RECEIVER_MT "claw.ipc.receiver"
#define IPC_WATCH_MT "claw.ipc.watch"
#define IPC_WRITER_MT "claw.ipc.writer"
#define IPC_DEADLINE_MT "claw.ipc.deadline"
#define IPC_MAX_SOURCES 32

typedef struct {
    claw_lua_ipc_handle_t endpoint;
    uint64_t sequence;
    claw_lua_job_id_t id;
} ipc_watch_t;

static int failure(lua_State *L, esp_err_t err)
{
    const char *code = "unavailable";
    switch (err) {
    case ESP_ERR_INVALID_STATE: code = "closed"; break;
    case ESP_ERR_INVALID_SIZE: code = "too_large"; break;
    case ESP_ERR_NOT_FOUND: code = "not_found"; break;
    case ESP_ERR_NO_MEM: code = "no_memory"; break;
    case ESP_ERR_NOT_FINISHED: code = "empty"; break;
    case ESP_ERR_INVALID_RESPONSE: code = "wrong_type"; break;
    case CLAW_LUA_ERR_BUSY: code = "full"; break;
    }
    return claw_lua_module_error(L, code, esp_err_to_name(err));
}

static int boolean_result(lua_State *L, esp_err_t err)
{
    if (err != ESP_OK) {
        return failure(L, err);
    }
    lua_pushboolean(L, true);
    return 1;
}

static int close_endpoint(lua_State *L)
{
    claw_lua_ipc_handle_t *endpoint = luaL_testudata(L, 1, CLAW_IPC_SENDER_MT);
    if (!endpoint) {
        endpoint = luaL_checkudata(L, 1, IPC_RECEIVER_MT);
    }
    claw_lua_ipc_release(*endpoint);
    *endpoint = NULL;
    return 0;
}

static claw_lua_ipc_handle_t *new_endpoint(lua_State *L, const char *mt)
{
    claw_lua_ipc_handle_t *endpoint = lua_newuserdatauv(L, sizeof(*endpoint), 0);
    *endpoint = NULL;
    luaL_setmetatable(L, mt);
    return endpoint;
}

static int ipc_open(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    claw_lua_ipc_handle_t *sender = new_endpoint(L, CLAW_IPC_SENDER_MT);
    esp_err_t err = claw_lua_ipc_open(L, id, sender);
    return err == ESP_OK ? 1 : failure(L, err);
}

static int ipc_self(lua_State *L)
{
    claw_lua_ipc_handle_t *receiver = new_endpoint(L, IPC_RECEIVER_MT);
    *receiver = claw_lua_ipc_self(L);
    claw_lua_ipc_retain(*receiver);
    return 1;
}

static int writer_close(lua_State *L)
{
    claw_lua_ipc_handle_t *e = luaL_checkudata(L, 1, IPC_WRITER_MT);
    claw_lua_ipc_stream_detach(*e);
    claw_lua_ipc_release(*e);
    *e = NULL;
    return 0;
}

static int open_writer(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    claw_lua_ipc_handle_t *writer = new_endpoint(L, IPC_WRITER_MT), e = NULL;
    esp_err_t err = claw_lua_ipc_open(L, id, &e);
    if (err == ESP_OK) {
        err = claw_lua_ipc_stream_claim(e);
    }
    if (err != ESP_OK) {
        claw_lua_ipc_release(e);
        if (err == CLAW_LUA_ERR_BUSY) {
            return claw_lua_module_error(L, "busy", "stream already has a writer");
        }
        return failure(L, err);
    }
    *writer = e;
    return 1;
}

static int stream_write(lua_State *L)
{
    claw_lua_ipc_handle_t *e = luaL_checkudata(L, 1, IPC_WRITER_MT);
    if (!*e) {
        return failure(L, ESP_ERR_INVALID_STATE);
    }
    const void *data;
    size_t size, written;
    if (lua_type(L, 2) == LUA_TSTRING) {
        data = lua_tolstring(L, 2, &size);
    } else {
        claw_lua_buffer_handle_t b = claw_lua_buffer_check(L, 2);
        data = claw_lua_buffer_data(b);
        size = claw_lua_buffer_capacity(b);
    }
    lua_Integer n = luaL_optinteger(L, 3, (lua_Integer)size);
    luaL_argcheck(L, n >= 0 && (size_t)n <= size, 3, "outside buffer");
    esp_err_t err = claw_lua_ipc_stream_write(*e, data, (size_t)n, &written);
    if (err != ESP_OK) {
        return failure(L, err);
    }
    lua_pushinteger(L, (lua_Integer)written);
    return 1;
}

static int ipc_send(lua_State *L)
{
    claw_lua_ipc_handle_t endpoint = claw_lua_ipc_check_sender(L, 1);
    size_t len;
    const void *data;
    if (lua_type(L, 2) == LUA_TUSERDATA) {
        claw_lua_buffer_handle_t b = claw_lua_buffer_check(L, 2);
        lua_Integer n = luaL_checkinteger(L, 3);
        luaL_argcheck(L, n >= 0 && (size_t)n <= claw_lua_buffer_capacity(b), 3, "outside buffer");
        data = claw_lua_buffer_data(b);
        len = (size_t)n;
    } else {
        data = luaL_checklstring(L, 2, &len);
    }
    return boolean_result(L, claw_lua_ipc_send(endpoint, data, len));
}

static claw_lua_ipc_handle_t receiver(lua_State *L)
{
    claw_lua_ipc_handle_t *e = luaL_checkudata(L, 1, IPC_RECEIVER_MT);
    luaL_argcheck(L, *e && *e == claw_lua_ipc_self(L), 1, "receiver is closed or foreign");
    return *e;
}

static int ipc_recv(lua_State *L)
{
    claw_lua_ipc_handle_t e = receiver(L);
    if (!claw_lua_ipc_ready(e, CLAW_IPC_INBOX)) {
        return failure(L, ESP_ERR_NOT_FINISHED);
    }
    size_t capacity = claw_lua_ipc_item_bytes(e), len = 0;
    char *buf = lua_newuserdatauv(L, capacity, 0);
    esp_err_t err = claw_lua_ipc_recv(e, buf, capacity, &len);
    if (err != ESP_OK) {
        return failure(L, err);
    }
    lua_pushlstring(L, buf, len);
    return 1;
}

static int ipc_recv_into(lua_State *L)
{
    claw_lua_ipc_handle_t e = receiver(L);
    claw_lua_buffer_handle_t b = claw_lua_buffer_check(L, 2);
    size_t len;
    esp_err_t err = claw_lua_ipc_recv(e, claw_lua_buffer_data(b), claw_lua_buffer_capacity(b), &len);
    if (err != ESP_OK) {
        return failure(L, err);
    }
    lua_pushinteger(L, (lua_Integer)len);
    return 1;
}

static int ipc_buffer(lua_State *L)
{
    lua_Integer bytes = luaL_checkinteger(L, 1);
    luaL_argcheck(L, bytes > 0, 1, "positive capacity required");
    claw_lua_buffer_handle_t b = claw_lua_buffer_new(L);
    esp_err_t err = claw_lua_buffer_resize(b, (size_t)bytes);
    return err == ESP_OK ? 1 : failure(L, err);
}

static int stream_read(lua_State *L)
{
    claw_lua_ipc_handle_t e = receiver(L);
    claw_lua_buffer_handle_t b = claw_lua_buffer_check(L, 2);
    size_t length, capacity = claw_lua_buffer_capacity(b);
    lua_Integer n = luaL_optinteger(L, 3, (lua_Integer)capacity);
    luaL_argcheck(L, n >= 0 && (size_t)n <= capacity, 3, "outside buffer");
    esp_err_t err = claw_lua_ipc_stream_read(e, claw_lua_buffer_data(b), (size_t)n, &length);
    if (err != ESP_OK) {
        return failure(L, err);
    }
    lua_pushinteger(L, (lua_Integer)length);
    return 1;
}

static int ipc_stats(lua_State *L)
{
    claw_lua_ipc_stats_t stats;
    claw_lua_ipc_stats(receiver(L), &stats);
    lua_createtable(L, 0, 6);
    lua_pushinteger(L, stats.backing_allocations); lua_setfield(L, -2, "backing_allocations");
    lua_pushinteger(L, stats.queued); lua_setfield(L, -2, "queued");
    lua_pushinteger(L, stats.peak_queued); lua_setfield(L, -2, "peak_queued");
    lua_pushinteger(L, stats.stream_available); lua_setfield(L, -2, "available");
    lua_pushinteger(L, stats.stream_capacity); lua_setfield(L, -2, "capacity");
    claw_lua_value_push_uint64(L, stats.dropped_bytes); lua_setfield(L, -2, "dropped_bytes");
    return 1;
}

static int ipc_deadline(lua_State *L)
{
    lua_Integer ms = luaL_checkinteger(L, 1);
    luaL_argcheck(L, ms >= 0 && ms <= INT32_MAX, 1, "invalid timeout");
    int64_t *at = lua_newuserdatauv(L, sizeof(*at), 0);
    *at = esp_timer_get_time() + (int64_t)ms * 1000;
    luaL_setmetatable(L, IPC_DEADLINE_MT);
    return 1;
}

static int ipc_buffer_string(lua_State *L)
{
    claw_lua_buffer_handle_t b = claw_lua_buffer_check(L, 1);
    lua_Integer len = luaL_checkinteger(L, 2);
    luaL_argcheck(L, len >= 0 && (size_t)len <= claw_lua_buffer_capacity(b), 2, "outside buffer");
    lua_pushlstring(L, claw_lua_buffer_data(b), (size_t)len);
    return 1;
}

static int ipc_request_cancel(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    claw_lua_ipc_handle_t e = NULL;
    esp_err_t err = claw_lua_ipc_open(L, id, &e);
    if (err == ESP_OK) {
        err = claw_lua_ipc_request_cancel(e);
    }
    claw_lua_ipc_release(e);
    return boolean_result(L, err);
}

static int ipc_cancelled(lua_State *L)
{
    lua_pushboolean(L, claw_lua_ipc_cancel_requested(claw_lua_ipc_self(L)));
    return 1;
}

static int ipc_progress(lua_State *L)
{
    lua_pushcfunction(L, claw_lua_json_encode);
    lua_pushvalue(L, 1);
    lua_call(L, 1, 1);
    size_t len;
    const char *json = lua_tolstring(L, -1, &len);
    return boolean_result(L, claw_lua_ipc_progress(claw_lua_ipc_self(L), json, len));
}

static int watch_close(lua_State *L)
{
    ipc_watch_t *w = luaL_checkudata(L, 1, IPC_WATCH_MT);
    claw_lua_ipc_unwatch(w->endpoint);
    claw_lua_ipc_release(w->endpoint);
    w->endpoint = NULL;
    return 0;
}

static int watch_progress(lua_State *L)
{
    ipc_watch_t *w = luaL_checkudata(L, 1, IPC_WATCH_MT);
    if (!w->endpoint) {
        return failure(L, ESP_ERR_INVALID_STATE);
    }
    char *json = NULL;
    esp_err_t err = claw_lua_ipc_read_progress(w->endpoint, &w->sequence, &json);
    if (err != ESP_OK) {
        return failure(L, err);
    }
    claw_lua_json_push_owned(L, json);
    claw_lua_value_push_uint64(L, w->sequence);
    return 2;
}

static int watch_result(lua_State *L)
{
    ipc_watch_t *w = luaL_checkudata(L, 1, IPC_WATCH_MT);
    if (!w->endpoint) {
        return failure(L, ESP_ERR_INVALID_STATE);
    }
    bool terminal;
    claw_lua_ipc_observed(w->endpoint, w->sequence, &terminal);
    if (!terminal) {
        return claw_lua_module_error(L, "pending", "job is active");
    }
    claw_lua_job_snapshot_t snapshot;
    esp_err_t err = claw_lua_runtime_get(claw_lua_runtime_from_state(L), CLAW_LUA_JOB_BY_ID, w->id, claw_lua_runtime_context(L), &snapshot);
    if (err != ESP_OK) {
        return failure(L, err);
    }
    claw_lua_json_push_owned(L, snapshot.json);
    watch_close(L);
    return 1;
}

static const char *const signals[] = {"inbox", "lvgl", "cancel", "driver", "stream", NULL};

static bool ipc_watch_ready(void *ctx)
{
    ipc_watch_t *w = ctx;
    if (!w->endpoint) {
        return true;
    }
    bool terminal = false;
    bool changed = claw_lua_ipc_observed(w->endpoint, w->sequence, &terminal);
    return terminal || changed;
}

static bool ipc_receiver_ready(void *ctx)
{
    claw_lua_ipc_handle_t *e = ctx;
    if (!*e) {
        return true;
    }
    return claw_lua_ipc_peek_ready(*e, CLAW_IPC_INBOX | CLAW_IPC_STREAM | CLAW_IPC_CANCEL) != 0;
}

static const claw_lua_wait_ops_t s_ipc_watch_wait_ops = {.ready = ipc_watch_ready};
static const claw_lua_wait_ops_t s_ipc_receiver_wait_ops = {.ready = ipc_receiver_ready};

static bool ipc_watch_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    ipc_watch_t *w = luaL_testudata(L, index, IPC_WATCH_MT);
    if (!w) {
        return false;
    }
    out->ops = &s_ipc_watch_wait_ops;
    out->ctx = w;
    return true;
}

static bool ipc_receiver_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    claw_lua_ipc_handle_t *e = luaL_testudata(L, index, IPC_RECEIVER_MT);
    if (!e || !*e || *e != claw_lua_ipc_self(L)) {
        return false;
    }
    out->ops = &s_ipc_receiver_wait_ops;
    out->ctx = e;
    return true;
}

static const claw_lua_wait_adapter_t s_ipc_watch_adapter = {.get_source = ipc_watch_get_source};
static const claw_lua_wait_adapter_t s_ipc_receiver_adapter = {.get_source = ipc_receiver_get_source};

typedef struct {
    claw_lua_ipc_handle_t endpoint;
    unsigned mask;
    ipc_watch_t *watches[IPC_MAX_SOURCES];
    size_t watch_count;
} ipc_wait_ctx_t;

static bool ipc_wait_ready(void *ctx)
{
    ipc_wait_ctx_t *w = ctx;
    if (claw_lua_ipc_peek_ready(w->endpoint, w->mask)) {
        return true;
    }
    for (size_t i = 0; i < w->watch_count; i++) {
        if (ipc_watch_ready(w->watches[i])) {
            return true;
        }
    }
    return false;
}

static const claw_lua_wait_ops_t s_ipc_wait_ops = {.ready = ipc_wait_ready};

static int ipc_wait(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    size_t count = lua_rawlen(L, 1);
    luaL_argcheck(L, count <= IPC_MAX_SOURCES, 1, "too many sources");
    ipc_wait_ctx_t wait_ctx = {.endpoint = claw_lua_ipc_self(L), .mask = CLAW_IPC_CANCEL};
    for (size_t i = 1; i <= count; i++) {
        lua_rawgeti(L, 1, i);
        if (lua_type(L, -1) == LUA_TSTRING) {
            wait_ctx.mask |= 1u << luaL_checkoption(L, -1, NULL, signals);
        } else {
            wait_ctx.watches[wait_ctx.watch_count++] = luaL_checkudata(L, -1, IPC_WATCH_MT);
        }
        lua_pop(L, 1);
    }
    int64_t *at = luaL_testudata(L, 2, IPC_DEADLINE_MT);
    lua_Integer ms = at ? -1 : luaL_optinteger(L, 2, -1);
    luaL_argcheck(L, ms >= -1 && ms <= INT32_MAX, 2, "invalid timeout");
    const claw_lua_wait_source_t source = {.ops = &s_ipc_wait_ops, .ctx = &wait_ctx};
    claw_lua_wait_result_t res;
    if (at) {
        res = claw_lua_wait_any_until(L, &source, 1, *at <= 0 ? 1 : *at, NULL);
    } else {
        uint32_t timeout_ms = ms < 0 ? CLAW_LUA_WAIT_INFINITE : (uint32_t)ms;
        res = claw_lua_wait_one(L, &source, timeout_ms);
    }
    lua_newtable(L);
    int ready = lua_gettop(L);
    if (res != CLAW_LUA_WAIT_READY) {
        return 1;
    }
    unsigned bits = claw_lua_ipc_ready(wait_ctx.endpoint, wait_ctx.mask);
    for (unsigned i = 0; signals[i]; i++) {
        if (bits & (1u << i)) {
            lua_pushboolean(L, true);
            lua_setfield(L, ready, signals[i]);
        }
    }
    for (size_t i = 1; i <= count; i++) {
        lua_rawgeti(L, 1, i);
        ipc_watch_t *w = luaL_testudata(L, -1, IPC_WATCH_MT);
        if (w) {
            bool terminal = false;
            bool changed = w->endpoint && claw_lua_ipc_observed(w->endpoint, w->sequence, &terminal);
            if (!w->endpoint || terminal || changed) {
                lua_pushstring(L, !w->endpoint ? "closed" : terminal ? "terminal" : "progress");
                lua_rawset(L, ready);
                continue;
            }
        }
        lua_pop(L, 1);
    }
    return 1;
}

static void methods(lua_State *L, const char *mt, const luaL_Reg *funcs, lua_CFunction close)
{
    luaL_newmetatable(L, mt);
    lua_pushcfunction(L, close); lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, close); lua_setfield(L, -2, "__close");
    lua_pushboolean(L, false); lua_setfield(L, -2, "__metatable");
    lua_newtable(L); luaL_setfuncs(L, funcs, 0); lua_setfield(L, -2, "__index");
    lua_pop(L, 1);
}

void lua_module_thread_push_ipc(lua_State *L)
{
    static const luaL_Reg tx[] = {{"send", ipc_send}, {"close", close_endpoint}, {NULL, NULL}};
    static const luaL_Reg rx[] = {{"recv", ipc_recv}, {"recv_into", ipc_recv_into}, {"read_into", stream_read},
        {"stats", ipc_stats}, {"close", close_endpoint}, {NULL, NULL}
    };
    static const luaL_Reg writer[] = {{"write", stream_write}, {"close", writer_close}, {NULL, NULL}};
    static const luaL_Reg watch[] = {{"progress", watch_progress}, {"result", watch_result}, {"close", watch_close}, {NULL, NULL}};
    static const luaL_Reg api[] = {{"open", ipc_open}, {"self", ipc_self}, {"wait", ipc_wait},
        {"buffer", ipc_buffer}, {"bytes", ipc_buffer_string}, {"stream_writer", open_writer},
        {"deadline", ipc_deadline}, {"request_cancel", ipc_request_cancel},
        {"cancel_requested", ipc_cancelled}, {"report_progress", ipc_progress}, {NULL, NULL}
    };
    methods(L, CLAW_IPC_SENDER_MT, tx, close_endpoint);
    methods(L, IPC_RECEIVER_MT, rx, close_endpoint);
    luaL_getmetatable(L, IPC_RECEIVER_MT);
    claw_lua_wait_register_metatable(L, -1, &s_ipc_receiver_adapter);
    lua_pop(L, 1);
    methods(L, IPC_WATCH_MT, watch, watch_close);
    luaL_getmetatable(L, IPC_WATCH_MT);
    claw_lua_wait_register_metatable(L, -1, &s_ipc_watch_adapter);
    lua_pop(L, 1);
    methods(L, IPC_WRITER_MT, writer, writer_close);
    luaL_newmetatable(L, IPC_DEADLINE_MT);
    lua_pushboolean(L, false); lua_setfield(L, -2, "__metatable"); lua_pop(L, 1);
    lua_newtable(L); luaL_setfuncs(L, api, 0);
}

static unsigned inbox_size(lua_State *L, const char *field, int fallback, int maximum)
{
    lua_getfield(L, -1, field);
    lua_Integer n = luaL_optinteger(L, -1, fallback);
    luaL_argcheck(L, n >= 1 && n <= maximum, 3, "invalid inbox capacity");
    lua_pop(L, 1);
    return (unsigned)n;
}

esp_err_t lua_module_thread_submit(lua_State *L, const claw_lua_request_t *request, int receipt, claw_lua_job_id_t id)
{
    claw_lua_ipc_config_t cfg = {0};
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "inbox");
        if (lua_istable(L, -1)) {
            cfg.depth = inbox_size(L, "depth", CLAW_IPC_DEFAULT_DEPTH, CLAW_IPC_MAX_DEPTH);
            cfg.item_bytes = inbox_size(L, "item_size", CLAW_IPC_DEFAULT_BYTES, CLAW_IPC_MAX_BYTES);
        } else if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TBOOLEAN);
            if (lua_toboolean(L, -1)) {
                cfg.depth = CLAW_IPC_DEFAULT_DEPTH;
                cfg.item_bytes = CLAW_IPC_DEFAULT_BYTES;
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "watch");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TBOOLEAN);
        }
        cfg.watch = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 3, "stream_bytes");
        lua_Integer size = luaL_optinteger(L, -1, 0);
        luaL_argcheck(L, size >= 0 && (size_t)size <= CLAW_IPC_MAX_STREAM_BYTES, 3, "invalid stream capacity");
        cfg.stream_bytes = (size_t)size;
        lua_pop(L, 1);
    }
    ipc_watch_t *w = NULL;
    if (cfg.watch) {
        w = lua_newuserdatauv(L, sizeof(*w), 0);
        memset(w, 0, sizeof(*w));
        luaL_setmetatable(L, IPC_WATCH_MT);
        lua_setfield(L, receipt, "watch");
    }
    esp_err_t err = claw_lua_ipc_start(L, request, &cfg, id, w ? &w->endpoint : NULL);
    if (w && err == ESP_OK) {
        memcpy(w->id, id, sizeof(w->id));
    }
    return err;
}
