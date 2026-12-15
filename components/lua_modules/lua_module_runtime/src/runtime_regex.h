/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Create the compiled-regex metatable in a Lua state
 *
 *        Call once while opening the "runtime" module, before runtime_regex_new() is reachable.
 *
 * @param[in] L  Lua state
 */
void runtime_regex_init(lua_State *L);

/**
 * @brief Lua C function implementing runtime.regex(pattern, options?)
 *
 * @param[in] L  Lua state
 *
 * @return Number of Lua results: the compiled regex, or `nil, {code, message}` on invalid input or resource exhaustion
 */
int runtime_regex_new(lua_State *L);

#ifdef __cplusplus
}
#endif
