/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_lua_module.h"
#include "esp_mcp_mgr.h"
#include "mcp_protocol.h"

#define LUA_MCP_MAX_RESPONSE_BYTES MCP_PROTOCOL_MAX_MESSAGE_BYTES
#define LUA_MCP_MAX_ARGUMENT_BYTES (16 * 1024)
#define LUA_MCP_DEFAULT_TIMEOUT_MS 20000
#define LUA_MCP_MAX_TIMEOUT_MS 120000
#define LUA_MCP_MAX_URL_BYTES 2048
#define LUA_MCP_MAX_ENDPOINT_BYTES 128
#define LUA_MCP_PROTOCOL_VERSION MCP_PROTOCOL_VERSION

typedef struct {
    lua_State *L;
    const char *url;
    const char *endpoint;
    int64_t deadline_us;
    size_t max_bytes;
    claw_lua_buffer_handle_t body;
    claw_lua_buffer_handle_t frame;
    const char *error_code;
    const char *error_message;
} lua_mcp_transport_config_t;

extern const esp_mcp_transport_t lua_mcp_transport;
