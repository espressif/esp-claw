/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Apply the MCP SDK's 16-bit wire limit to the shared bounded JSON parser.
#include "mcp_protocol.h"
#include "claw_json.h"
cJSON *mcp_protocol_parse_json(const char *text, size_t length)
{
    return claw_json_parse_bounded(text, length, MCP_PROTOCOL_MAX_MESSAGE_BYTES);
}
