/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Shared, length-aware JSON values for module, argument and job boundaries.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CLAW_LUA_VALUE_OK,
    CLAW_LUA_VALUE_TYPE,
    CLAW_LUA_VALUE_DEPTH,
    CLAW_LUA_VALUE_NUMBER,
    CLAW_LUA_VALUE_UTF8,
    CLAW_LUA_VALUE_WRITE,
} claw_lua_value_error_t;

typedef bool (*claw_lua_value_write_fn)(void *ctx, const char *data, size_t length);

// The sink owns its buffers. Call inside a Lua protected boundary: stack growth
// can raise OOM, even though value-validation failures are returned explicitly.
claw_lua_value_error_t claw_lua_json_write(lua_State *L, int index,
                                           claw_lua_value_write_fn write, void *ctx);
const char *claw_lua_value_error_name(claw_lua_value_error_t error);
// Preserve counters on builds with a 32-bit Lua integer and float.
void claw_lua_value_push_uint64(lua_State *L, uint64_t value);
// Quote a UTF-8 byte span without requiring a VM; caller frees the output.
claw_lua_value_error_t claw_lua_json_quote(const char *text, size_t length, char **out_json);
// Push one value; invalid input raises a Lua error. Decoding allocates through
// the Lua allocator, so VM budgets and protected OOM cleanup cover all values.
void claw_lua_json_decode(lua_State *L, const char *text, size_t length);
// Take a malloc-owned JSON buffer, releasing it on both success and Lua errors.
void claw_lua_json_push_owned(lua_State *L, char *text);
// Lua entry points used by require("json") and by protected runtime calls.
void claw_lua_json_new_array(lua_State *L);
int claw_lua_json_encode(lua_State *L);
int claw_lua_json_open(lua_State *L);

#ifdef __cplusplus
}
#endif
