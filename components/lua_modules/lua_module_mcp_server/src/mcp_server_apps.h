/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "mcp_server_internal.h"
#include "app_package.h"
char *claw_mcp_app_directory(const mcp_session_t *session, const char *app_id);
cJSON *claw_mcp_app_workspace_call(const mcp_session_t *session, const char *name, const cJSON *args);
cJSON *claw_mcp_app_check(claw_mcp_server_handle_t server, const mcp_session_t *session,
                          const char *app_id, const char *directory);
cJSON *claw_mcp_apps_call(claw_mcp_server_handle_t server, mcp_session_t *session, const char *name, const cJSON *args);
