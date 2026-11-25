/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief MCP server settings structure
 *
 *        Fields are generated from `mcp_server_settings.def`.
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "mcp_server_settings.def"
#undef SETTINGS_FIELD
} mcp_server_settings_t;

/**
 * @brief Settings schema descriptor for MCP server configuration
 */
extern const settings_schema_t mcp_server_settings_schema;

#ifdef __cplusplus
}
#endif
