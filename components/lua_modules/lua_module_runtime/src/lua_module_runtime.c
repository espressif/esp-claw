/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_runtime.h"
#include <inttypes.h>
#include <stdio.h>
#include "lauxlib.h"
#include "runtime_regex.h"

static void runtime_id(lua_State *L, const char *field, uint64_t value)
{
    char text[24];
    snprintf(text, sizeof(text), "%" PRIu64, value);
    lua_pushstring(L, text); lua_setfield(L, -2, field);
}

static void runtime_text(lua_State *L, const char *field, const char *text)
{
    if (text) {
        lua_pushstring(L, text);
        lua_setfield(L, -2, field);
    }
}

static int runtime_context(lua_State *L)
{
    const claw_execution_context_t *context = claw_lua_runtime_context(L);
    if (!context) {
        return claw_lua_module_error(L, "invalid_state", "no execution context");
    }
    static const char *sources[] = {"model", "router", "console", "service", "mcp"};
    lua_createtable(L, 0, 11);
    runtime_text(L, "source", sources[context->source]);
    lua_pushinteger(L, (lua_Integer)claw_lua_runtime_inline_result_limit(L));
    lua_setfield(L, -2, "max_inline_result_bytes");
    runtime_text(L, "script_path", claw_lua_runtime_script_path(L));
    runtime_text(L, "job_id", claw_lua_runtime_job_id(L));
    runtime_text(L, "principal", context->principal);
    runtime_text(L, "tool_call_id", context->tool_call_id);
    runtime_text(L, "channel", context->channel);
    runtime_text(L, "chat_id", context->chat_id);
    runtime_text(L, "correlation_id", context->correlation_id);
    runtime_id(L, "session_id", context->session_id);
    runtime_id(L, "agent_id", context->agent_id);
    runtime_id(L, "turn_id", context->turn_id);
    runtime_id(L, "request_id", context->request_id);
    return 1;
}

static int runtime_open(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"context", runtime_context}, {"modules", claw_lua_runtime_push_modules},
        {"check", claw_lua_runtime_check}, {"resources", claw_lua_runtime_resources},
        {"regex", runtime_regex_new}, {NULL, NULL}
    };
    runtime_regex_init(L);
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_runtime_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "runtime", runtime_open, NULL, NULL);
}
