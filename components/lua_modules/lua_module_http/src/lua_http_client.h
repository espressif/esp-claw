/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Execute a bounded synchronous HTTP/HTTPS request using a fixed host allowlist
 *
 *        Native helper for Lua modules that own a fixed endpoint policy (not a Lua RPC API).
 *        Reads request options from the Lua table at stack index options, validates the URL and
 *        optional output_path, and enforces same-origin redirects when custom headers or a request
 *        body are sent.
 *
 * @param[in,out] L                 Lua state
 * @param[in]     options           Lua stack index of the request options table
 * @param[in]     allowlist         Comma-separated host allowlist passed to claw_http_url_allowed()
 * @param[in]     follow_redirects  True to follow up to 5 HTTP redirects, false to return redirect responses directly
 *
 * @return Number of Lua return values pushed (1 response table on success, or 2 values `nil, error` on runtime error)
 */
int lua_http_request_with_policy(lua_State *L, int options, const char *allowlist, bool follow_redirects);

#ifdef __cplusplus
}
#endif
