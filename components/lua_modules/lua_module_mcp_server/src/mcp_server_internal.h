/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// HTTP owns request/session mutation; Lua Runtime owns all executing jobs.
#pragma once
#include <stdatomic.h>
#include "claw_mcp_server.h"
#include "cJSON.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#define MCP_SERVER_MAX_INPUT_BYTES (16 * 1024)
#define MCP_SERVER_INLINE_BYTES 4096
#define MCP_SERVER_MAX_SESSIONS 8
#define MCP_SERVER_SESSION_BYTES 33
#define MCP_SERVER_SESSION_TTL_US (600LL * 1000 * 1000)
#define MCP_SERVER_CHUNK_BYTES 8192
#define MCP_SERVER_MAX_UPLOAD_BYTES 65536
#define MCP_SERVER_MAX_FILES 32
#define MCP_SERVER_POLL_MS 20
#if CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT
#define MCP_SERVER_GUIDE "ESP-Claw development: start with device.describe and lua.modules. For a photo App use app.reference(topic=quickstart) or espclaw://app/quickstart for upload-ready project files, the local JPEG input and preflight. App spec and guide are available via app.reference. To look up a Lua API, list a module's sections with lua.reference(kind=sections, module=...), then read a section by id. Check display readiness with lua.probe(topic=display). Upload, validate and install the complete App with the validated revision before starting. Keep the session for App status, logs and stop; DELETE cancels session debug jobs and retains installed Apps."
#endif
typedef struct {
    claw_mcp_script_config_t config;
} mcp_script_t;
typedef struct {
    char token[MCP_SERVER_SESSION_BYTES];
    char protocol[32];
    uint64_t id;
    int64_t expires_us;
    bool initialized;
} mcp_session_t;
struct claw_mcp_server_t {
    claw_mcp_server_config_t config;
    SemaphoreHandle_t control;
    atomic_bool stopping;
    bool running;
    httpd_handle_t http;
    char *endpoint, *uri;
    mcp_mdns_config_t identity;
    mcp_script_t scripts[CLAW_MCP_MAX_TOOLS];
    size_t script_count;
    mcp_session_t sessions[MCP_SERVER_MAX_SESSIONS];
};
esp_err_t claw_mcp_http_start(claw_mcp_server_handle_t server);
void claw_mcp_clear_session(claw_mcp_server_handle_t server, mcp_session_t *session);
void claw_mcp_context(const mcp_session_t *session, claw_execution_context_t *out);
cJSON *claw_mcp_tool_result(cJSON *value, bool failed);
cJSON *claw_mcp_tool_error(const char *code, const char *message);
cJSON *claw_mcp_tools_list(claw_mcp_server_handle_t server);
cJSON *claw_mcp_tools_call(claw_mcp_server_handle_t server, mcp_session_t *session, const char *name, const cJSON *args);
bool claw_mcp_development_tool(const char *name);
cJSON *claw_mcp_development_call(claw_mcp_server_handle_t server, mcp_session_t *session, const char *name, const cJSON *args);
bool claw_mcp_development_catalog(cJSON *tools);
cJSON *claw_mcp_references(claw_mcp_server_handle_t server, const cJSON *args);
cJSON *claw_mcp_reference_query(const cJSON *args, size_t default_maximum);
cJSON *claw_mcp_app_reference(claw_mcp_server_handle_t server, const cJSON *args);
bool claw_mcp_owned_path(const mcp_session_t *session, const char *path);

size_t claw_mcp_utf8_prefix(const char *text, size_t length);
