/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Fake MCP server behind the wrapped esp_http_client API
 *
 * The server answers initialize, notifications/initialized, tools/list, tools/call and session DELETE requests.
 * Path fragments of the request URL select faults: "sse", "large", "badid", "badproto", "redirect", "nul",
 * "headers", "sessionchange", "rpc" and "remote".
 */

/**
 * @brief Reset the request counter and release a paused server
 */
void mcp_http_fake_reset(void);

/**
 * @brief Get the number of performed HTTP requests since the last reset
 */
unsigned mcp_http_fake_calls(void);

/**
 * @brief Get the number of HTTP clients that are initialized but not cleaned up
 */
unsigned mcp_http_fake_active(void);

/**
 * @brief Hold every request inside esp_http_client_perform() until released
 *
 * @param[in] paused  true to hold requests, false to release them
 */
void mcp_http_fake_pause(bool paused);

/**
 * @brief Check whether a request entered esp_http_client_perform() since the last pause change
 */
bool mcp_http_fake_started(void);

#ifdef __cplusplus
}
#endif
