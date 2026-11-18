/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Typed asynchronous session control; authorization uses the immutable host context.
#include "lua_module_agent.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "claw_lua_value.h"
#include "lauxlib.h"

#define AGENT_INPUT_BYTES (64 * 1024)
#define AGENT_LIST_MAX 512
#define AGENT_LIST_RETRIES 3
typedef enum {
    OP_CREATE,
    OP_OPEN,
    OP_SUBMIT,
    OP_INPUT,
    OP_RESPOND,
    OP_INTERRUPT,
    OP_CANCEL,
    OP_CLOSE,
    OP_DELETE
} operation_t;

static int agent_error(lua_State *L, esp_err_t err)
{
    const char *code = err == ESP_ERR_NOT_ALLOWED     ? "forbidden"
                       : err == ESP_ERR_NOT_FOUND     ? "not_found"
                       : err == ESP_ERR_INVALID_STATE ? "invalid_state"
                       : err == ESP_ERR_INVALID_SIZE  ? "too_large"
                       : err == ESP_ERR_INVALID_ARG   ? "invalid_argument"
                       : err == ESP_ERR_NO_MEM        ? "no_memory"
                                                      : "agent_failed";
    return claw_lua_module_error(L, code, esp_err_to_name(err));
}
static void push_id(lua_State *L, uint32_t id)
{
    if ((uint64_t)id <= (uint64_t)LUA_MAXINTEGER)
        lua_pushinteger(L, (lua_Integer)id);
    else {
        char text[16];
        snprintf(text, sizeof(text), "%" PRIu32, id);
        lua_pushstring(L, text);
    }
}
static uint32_t read_id(lua_State *L, int index)
{
    uint64_t value = 0;
    if (lua_isinteger(L, index)) {
        lua_Integer integer = lua_tointeger(L, index);
        luaL_argcheck(L, integer > 0 && (uint64_t)integer <= UINT32_MAX, index, "id must be 1..4294967295");
        return (uint32_t)integer;
    }
    luaL_checktype(L, index, LUA_TSTRING);
    size_t length;
    const char *text = lua_tolstring(L, index, &length);
    luaL_argcheck(L, length > 0 && length <= 10, index, "id must be decimal integer or string");
    for (size_t i = 0; i < length; ++i) {
        luaL_argcheck(L, text[i] >= '0' && text[i] <= '9', index, "id must contain digits only");
        value = value * 10 + (unsigned)(text[i] - '0');
    }
    luaL_argcheck(L, value > 0 && value <= UINT32_MAX, index, "id out of range");
    return (uint32_t)value;
}
static const char *read_text(lua_State *L, int index)
{
    luaL_checktype(L, index, LUA_TSTRING);
    size_t size;
    const char *text = lua_tolstring(L, index, &size);
    luaL_argcheck(L, size <= AGENT_INPUT_BYTES && strlen(text) == size, index, "text too large or contains NUL");
    return text;
}
static void check_keys(lua_State *L, const char *const *keys)
{
    lua_pushnil(L);
    while (lua_next(L, 1)) {
        bool found = false;
        if (lua_type(L, -2) == LUA_TSTRING) {
            size_t length;
            const char *name = lua_tolstring(L, -2, &length);
            for (size_t i = 0; keys[i]; ++i)
                if (strlen(keys[i]) == length && !memcmp(name, keys[i], length))
                    found = true;
        }
        luaL_argcheck(L, found, 1, "unknown session option");
        lua_pop(L, 1);
    }
}
static int agent_change(lua_State *L, operation_t op)
{
    agent_host_handle_t h = claw_lua_module_context(L, "agent");
    const claw_execution_context_t *ctx = claw_lua_runtime_context(L);
    if (!h || !ctx)
        return claw_lua_module_error(L, "unavailable", "Agent service is unavailable");
    uint32_t id = 0, request = 0;
    const char *text = NULL;
    claw_agent_session_persistence_t persistence = CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT;
    if (op == OP_CREATE) {
        static const char *const keys[] = {"persistence", NULL};
        luaL_checktype(L, 1, LUA_TTABLE);
        check_keys(L, keys);
        lua_getfield(L, 1, "persistence");
        const char *p = read_text(L, -1);
        luaL_argcheck(L, !strcmp(p, "persistent") || !strcmp(p, "ephemeral"), 1,
                      "persistence must be persistent or ephemeral");
        if (!strcmp(p, "ephemeral"))
            persistence = CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL;
    } else if (op == OP_INPUT) {
        static const char *const keys[] = {"session_id", "request_id", "text", NULL};
        luaL_checktype(L, 1, LUA_TTABLE);
        check_keys(L, keys);
        lua_getfield(L, 1, "session_id");
        if (!lua_isnil(L, -1))
            id = read_id(L, -1);
        else if (ctx->session_id <= UINT32_MAX)
            id = (uint32_t)ctx->session_id;
        lua_getfield(L, 1, "request_id");
        if (!lua_isnil(L, -1)) {
            if (lua_isinteger(L, -1) && lua_tointeger(L, -1) == 0)
                request = 0;
            else
                request = read_id(L, -1);
        } else if (ctx->request_id <= UINT32_MAX)
            request = (uint32_t)ctx->request_id;
        else
            return agent_error(L, ESP_ERR_INVALID_ARG);
        lua_getfield(L, 1, "text");
        text = read_text(L, -1);
    } else {
        id = read_id(L, 1);
        if (op == OP_SUBMIT)
            text = read_text(L, 2);
        if (op == OP_RESPOND) {
            request = read_id(L, 2);
            text = read_text(L, 3);
        }
    }
    if (op != OP_CREATE && !id)
        return agent_error(L, ESP_ERR_INVALID_ARG);
    // Allocate the known receipt before issuing a side effect.
    lua_createtable(L, 0, 3);
    if (id) {
        push_id(L, id);
        lua_setfield(L, -2, "session_id");
    }
    if (request) {
        push_id(L, request);
        lua_setfield(L, -2, "request_id");
    }
    lua_pushstring(L, op == OP_CREATE ? "created" : op == OP_OPEN ? "opened" : "accepted");
    lua_setfield(L, -2, "status");
    if (claw_lua_runtime_stop_requested(L))
        return claw_lua_module_error(L, "cancelled", "Job stopped before session operation");
    esp_err_t err;
    switch (op) {
    case OP_CREATE:
        err = agent_host_session_create(h, ctx, persistence, &id);
        break;
    case OP_OPEN:
        err = agent_host_session_open(h, ctx, id);
        break;
    case OP_SUBMIT:
        err = agent_host_session_submit(h, ctx, id, text);
        break;
    case OP_INPUT:
        err = agent_host_session_input(h, ctx, id, request, text);
        break;
    case OP_RESPOND:
        err = agent_host_session_respond(h, ctx, id, request, text);
        break;
    case OP_INTERRUPT:
        err = agent_host_session_interrupt(h, ctx, id);
        break;
    case OP_CANCEL:
        err = agent_host_session_cancel(h, ctx, id);
        break;
    case OP_CLOSE:
        err = agent_host_session_close(h, ctx, id);
        break;
    case OP_DELETE:
        err = agent_host_session_delete(h, ctx, id);
        break;
    default:
        err = ESP_ERR_INVALID_ARG;
        break;
    }
    if (err != ESP_OK)
        return agent_error(L, err);
    if (op == OP_CREATE) {
        push_id(L, id);
        lua_setfield(L, -2, "session_id");
    }
    return 1;
}
#define CHANGE(name, op)                                                                                               \
    static int agent_##name(lua_State *L)                                                                              \
    {                                                                                                                  \
        return agent_change(L, op);                                                                                    \
    }
CHANGE(create, OP_CREATE)
CHANGE(open, OP_OPEN)
CHANGE(submit, OP_SUBMIT) CHANGE(input, OP_INPUT) CHANGE(respond, OP_RESPOND) CHANGE(interrupt, OP_INTERRUPT)
    CHANGE(cancel, OP_CANCEL) CHANGE(close, OP_CLOSE) CHANGE(delete, OP_DELETE)
#undef CHANGE
        static int agent_list(lua_State *L)
{
    agent_host_handle_t h = claw_lua_module_context(L, "agent");
    const claw_execution_context_t *ctx = claw_lua_runtime_context(L);
    if (!h || !ctx)
        return claw_lua_module_error(L, "unavailable", "Agent service is unavailable");
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    esp_err_t err = ESP_ERR_INVALID_SIZE;
    size_t count = 0;
    for (unsigned i = 0; i < AGENT_LIST_RETRIES; ++i) {
        err = agent_host_session_list(h, ctx, NULL, 0, &count);
        if (err != ESP_OK && err != ESP_ERR_INVALID_SIZE)
            break;
        if (count > AGENT_LIST_MAX) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        if (!count) {
            err = ESP_OK;
            break;
        }
        err = claw_lua_buffer_resize(buffer, count * sizeof(uint32_t));
        if (err != ESP_OK)
            break;
        err = agent_host_session_list(h, ctx, claw_lua_buffer_data(buffer), count, &count);
        if (err != ESP_ERR_INVALID_SIZE)
            break;
    }
    if (err != ESP_OK) {
        claw_lua_buffer_release(buffer);
        return agent_error(L, err);
    }
    claw_lua_json_new_array(L);
    const uint32_t *ids = claw_lua_buffer_data(buffer);
    for (size_t i = 0; i < count; ++i) {
        push_id(L, ids[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    claw_lua_buffer_release(buffer);
    return 1;
}
static int open_agent(lua_State *L)
{
    static const luaL_Reg methods[] = {{"create", agent_create},
                                       {"open", agent_open},
                                       {"list", agent_list},
                                       {"submit", agent_submit},
                                       {"input", agent_input},
                                       {"respond", agent_respond},
                                       {"interrupt", agent_interrupt},
                                       {"cancel", agent_cancel},
                                       {"close", agent_close},
                                       {"delete", agent_delete},
                                       {NULL, NULL}};
    lua_createtable(L, 0, 1);
    luaL_newlib(L, methods);
    lua_setfield(L, -2, "session");
    return 1;
}
esp_err_t lua_module_agent_register(claw_lua_runtime_handle_t runtime, agent_host_handle_t service)
{
    if (!service)
        return ESP_ERR_INVALID_ARG;
    return claw_lua_runtime_register_module(runtime, "agent", open_agent, service, NULL);
}
static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_agent_register(runtime, ctx);
}
const claw_lua_module_desc_t lua_module_agent_desc = {.id = "agent", .install = install};
