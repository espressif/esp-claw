/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native helper for modules that own a fixed endpoint policy. Not a Lua RPC API.
#pragma once
#include <stdbool.h>
#include "lua.h"
int lua_http_request_with_policy(lua_State *L, int options, const char *allowlist, bool follow_redirects);
