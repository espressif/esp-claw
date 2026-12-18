/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mcp_server_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE mcp_server_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "mcp_server_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t mcp_server_settings_schema = SETTINGS_SCHEMA("mcp_server", "cfg_mcp", mcp_server_settings_t, fields, NULL);
