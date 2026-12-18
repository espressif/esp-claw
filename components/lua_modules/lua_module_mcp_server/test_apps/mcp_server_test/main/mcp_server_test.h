/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>

#include "cJSON.h"
#include "claw_app_service.h"
#include "claw_lua_runtime.h"
#include "claw_mcp_server.h"
#include "mcp_server_fake.h"

#define MCP_TEST_HTTP_OK                 200
#define MCP_TEST_HTTP_ACCEPTED           202
#define MCP_TEST_HTTP_NO_CONTENT         204
#define MCP_TEST_HTTP_FORBIDDEN          403
#define MCP_TEST_HTTP_NOT_FOUND          404
#define MCP_TEST_HTTP_METHOD_NOT_ALLOWED 405
#define MCP_TEST_RPC_INVALID_PARAMS      -32602
#define MCP_TEST_PROTOCOL                "2025-11-25"
#define MCP_TEST_JOB_TIMEOUT_MS          5000
#define MCP_TEST_POLL_LIMIT              3000

/*
 * Every case gets a started runtime with the mcp_server, runtime, thread, app, json and test_scope modules, an App
 * service over <root>/apps, mDNS discovery and a stopped development-enabled MCP server.
 */
claw_lua_runtime_handle_t mcp_test_runtime(void);

claw_app_service_handle_t mcp_test_apps(void);

claw_mcp_server_handle_t mcp_test_server(void);

mcp_mdns_handle_t mcp_test_discovery(void);

const char *mcp_test_data_root(void);

const claw_execution_context_t *mcp_test_host(void);

void mcp_test_run(const char *code, claw_lua_job_status_t expected);

void mcp_test_write_script(const char *name, const char *code);

void mcp_test_initialize(char token[MCP_SERVER_FAKE_SESSION_BYTES]);

/* Start the server and open two independent sessions. */
void mcp_test_open_sessions(char first[MCP_SERVER_FAKE_SESSION_BYTES], char second[MCP_SERVER_FAKE_SESSION_BYTES]);

mcp_server_fake_response_t mcp_test_call(const char *token, const char *name, const char *args);

/* Takes the response body and returns its parsed JSON-RPC envelope. */
cJSON *mcp_test_response_json(mcp_server_fake_response_t response, int status);

/* Takes args and returns the parsed JSON-RPC envelope. */
cJSON *mcp_test_object_call(const char *token, const char *name, cJSON *args);

cJSON *mcp_test_id_call(const char *token, const char *name, const char *job_id);

/* Takes args; asserts the tool error state and returns a copy of structuredContent. */
cJSON *mcp_test_tool(const char *token, const char *name, cJSON *args, bool error);

cJSON *mcp_test_snapshot(cJSON *root);

bool mcp_test_is_tool_error(const cJSON *root);

void mcp_test_sleep_ms(unsigned ms);
