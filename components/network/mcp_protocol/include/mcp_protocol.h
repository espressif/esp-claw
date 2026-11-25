/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Shared limits at the MCP SDK's cJSON/16-bit wire boundary.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#define MCP_PROTOCOL_MAX_MESSAGE_BYTES UINT16_MAX
#define MCP_PROTOCOL_VERSION "2025-11-25"
cJSON *mcp_protocol_parse_json(const char *text, size_t length);
