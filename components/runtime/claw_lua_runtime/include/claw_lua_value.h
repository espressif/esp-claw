/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Error codes for length-aware Lua/JSON value conversion
 */
typedef enum {
    CLAW_LUA_VALUE_OK,     /*!< Conversion succeeded */
    CLAW_LUA_VALUE_TYPE,   /*!< Unsupported Lua type or sparse/mixed table */
    CLAW_LUA_VALUE_DEPTH,  /*!< Cyclic or excessively deep value, or Lua stack limit reached */
    CLAW_LUA_VALUE_NUMBER, /*!< Non-finite number or integer outside safe JSON range */
    CLAW_LUA_VALUE_UTF8,   /*!< Invalid UTF-8 byte sequence */
    CLAW_LUA_VALUE_WRITE,  /*!< Output sink rejected write, budget exceeded, or allocation failed */
} claw_lua_value_error_t;

/**
 * @brief Streaming output callback used by claw_lua_json_write()
 *
 * @param[in] ctx     Caller-owned sink context
 * @param[in] data    Chunk bytes to emit
 * @param[in] length  Number of bytes in data
 *
 * @return
 *       - true   Chunk accepted
 *       - false  Write failed; encoding stops with CLAW_LUA_VALUE_WRITE
 */
typedef bool (*claw_lua_value_write_fn)(void *ctx, const char *data, size_t length);

/**
 * @brief Stream a Lua stack value as JSON into a caller-supplied write sink
 *
 *        The sink owns its buffers. Value validation failures are returned explicitly.
 *
 * @note Call inside a Lua protected boundary: stack growth may raise OOM.
 *
 * @param[in] L      Lua state
 * @param[in] index  Lua stack index of the value to encode
 * @param[in] write  Output sink callback
 * @param[in] ctx    User context passed to write
 *
 * @return
 *       - CLAW_LUA_VALUE_OK      Encoding succeeded
 *       - CLAW_LUA_VALUE_TYPE    Unsupported Lua type or sparse/mixed table
 *       - CLAW_LUA_VALUE_DEPTH   Nesting depth or Lua stack limit exceeded
 *       - CLAW_LUA_VALUE_NUMBER  Non-finite number or unsafe integer
 *       - CLAW_LUA_VALUE_UTF8    String contains invalid UTF-8
 *       - CLAW_LUA_VALUE_WRITE   write is NULL or returned false
 */
claw_lua_value_error_t claw_lua_json_write(lua_State *L, int index,
                                           claw_lua_value_write_fn write, void *ctx);

/**
 * @brief Get a human-readable description for a value conversion error
 *
 * @param[in] error  Error code
 *
 * @return Static error description string
 */
const char *claw_lua_value_error_name(claw_lua_value_error_t error);

/**
 * @brief Push a 64-bit unsigned integer onto the Lua stack without precision loss
 *
 *        Pushes a Lua integer when representable, otherwise a decimal string, preserving
 *        counters on builds with 32-bit Lua integers and floats.
 *
 * @param[in] L      Lua state
 * @param[in] value  Unsigned 64-bit value to push
 */
void claw_lua_value_push_uint64(lua_State *L, uint64_t value);

/**
 * @brief Encode a UTF-8 byte span as a quoted JSON string without requiring a Lua VM
 *
 *        Caller owns *out_json and must free it with free().
 *
 * @param[in]  text      UTF-8 input bytes
 * @param[in]  length    Length of text in bytes
 * @param[out] out_json  Allocated null-terminated JSON string literal, NULL on failure
 *
 * @return
 *       - CLAW_LUA_VALUE_OK     Encoding succeeded
 *       - CLAW_LUA_VALUE_UTF8   text contains invalid UTF-8
 *       - CLAW_LUA_VALUE_WRITE  Output exceeded encode limit or allocation failed
 */
claw_lua_value_error_t claw_lua_json_quote(const char *text, size_t length, char **out_json);

/**
 * @brief Decode a JSON byte span and push the resulting value onto the Lua stack
 *
 *        Allocates through the Lua allocator so VM budgets and protected OOM cleanup cover all
 *        decoded values. Raises a Lua error on invalid UTF-8, syntax errors, or budget overflow.
 *
 * @param[in] L       Lua state
 * @param[in] text    UTF-8 JSON input bytes (must not contain embedded NUL bytes)
 * @param[in] length  Length of text in bytes
 */
void claw_lua_json_decode(lua_State *L, const char *text, size_t length);

/**
 * @brief Decode a malloc-owned JSON string and push the result onto the Lua stack
 *
 *        Takes ownership of text and frees it on both success and Lua errors.
 *        Raises a Lua error if text is NULL, invalid JSON, or out of memory.
 *
 * @param[in] L     Lua state
 * @param[in] text  Heap-allocated null-terminated JSON string; always freed by this call
 */
void claw_lua_json_push_owned(lua_State *L, char *text);

/**
 * @brief Create a new Lua table tagged to encode as a JSON array and push it onto the stack
 *
 * @param[in] L  Lua state
 */
void claw_lua_json_new_array(lua_State *L);

/**
 * @brief Lua C function implementing `json.encode(value)`
 *
 *        Raises a Lua error on validation or allocation failure.
 *
 * @param[in] L  Lua state with the value to encode at index 1
 *
 * @return Number of values pushed onto the Lua stack (always 1)
 */
int claw_lua_json_encode(lua_State *L);

/**
 * @brief Lua module loader implementing `require("json")`
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (always 1)
 */
int claw_lua_json_open(lua_State *L);

#ifdef __cplusplus
}
#endif
