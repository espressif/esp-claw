/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum MCP wire message size in bytes at the 16-bit SDK boundary
 */
#define MCP_PROTOCOL_MAX_MESSAGE_BYTES UINT16_MAX

/**
 * @brief Supported Model Context Protocol (MCP) revision string
 */
#define MCP_PROTOCOL_VERSION "2025-11-25"

/**
 * @brief Parse a bounded UTF-8 JSON message within MCP_PROTOCOL_MAX_MESSAGE_BYTES
 *
 *        Caller owns the returned cJSON object and must free it with cJSON_Delete().
 *
 * @param[in] text    UTF-8 JSON buffer (need not be NUL-terminated; embedded NULs are rejected)
 * @param[in] length  Buffer length in bytes
 *
 * @return Parsed cJSON root on success, or NULL if invalid, oversized, malformed UTF-8, or parse failed
 */
cJSON *mcp_protocol_parse_json(const char *text, size_t length);

#ifdef __cplusplus
}
#endif
