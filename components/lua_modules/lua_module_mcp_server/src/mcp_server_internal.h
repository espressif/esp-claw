#pragma once
#include <stdatomic.h>
#include "claw_mcp_server.h"
#include "esp_http_server.h"
#include "esp_mcp_engine.h"
#include "esp_mcp_mgr.h"
#include "esp_mcp_tool.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define MCP_SERVER_MAX_INPUT_BYTES (16 * 1024)
#define MCP_SERVER_INLINE_BYTES 4096
#define MCP_SERVER_MAX_SESSIONS 8
#define MCP_SERVER_SESSION_BYTES 33
#define MCP_SERVER_SESSION_TTL_US (600LL * 1000 * 1000)
#define MCP_SERVER_POLL_MS 50

typedef struct {
    claw_mcp_script_config_t config;
    esp_mcp_tool_t *tool; // Engine owns the SDK tool after successful registration.
} mcp_script_t;
typedef struct {
    char token[MCP_SERVER_SESSION_BYTES];
    char protocol[32];
    uint64_t id;
    int64_t expires_us;
} mcp_session_t;
struct claw_mcp_server_t {
    claw_mcp_server_config_t config;
    SemaphoreHandle_t control;
    atomic_bool stopping;
    bool running;
    esp_mcp_t *engine;
    esp_mcp_mgr_handle_t manager;
    httpd_handle_t http;
    char *endpoint, *uri;
    mcp_mdns_config_t identity;
    mcp_script_t scripts[CLAW_MCP_MAX_TOOLS];
    size_t script_count;
    mcp_session_t sessions[MCP_SERVER_MAX_SESSIONS]; // Used only by HTTP's serial handler.
};

typedef struct {
    claw_mcp_server_handle_t server;
    mcp_script_t *script;
    httpd_req_t *http;
    mcp_session_t *session;
    char *input, *arguments;
    cJSON *request;
    uint8_t *response;
    claw_lua_job_id_t job;
    claw_execution_context_t context;
} mcp_call_t;
// SDK callback lacks user_ctx. This scoped pointer is set by the serial HTTP
// handler, borrowed only during esp_mcp_mgr_req_handle, and cleared on every exit.
extern _Thread_local mcp_call_t *claw_mcp_current_call;
extern const esp_mcp_transport_t claw_mcp_http_transport;
esp_err_t claw_mcp_execute_script(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result);
void claw_mcp_clear_session(claw_mcp_server_handle_t server, mcp_session_t *session);
