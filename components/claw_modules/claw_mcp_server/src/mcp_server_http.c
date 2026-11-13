// Serial Streamable HTTP requests carry scoped SDK callback context and session identity.
#include "mcp_server_internal.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "mcp_protocol.h"

_Thread_local mcp_call_t *claw_mcp_current_call;
typedef struct {
    claw_mcp_server_handle_t server;
} mcp_http_t;
static mcp_http_t *http_from_handle(esp_mcp_transport_handle_t handle)
{
    return (mcp_http_t *)(uintptr_t)handle;
}

static bool client_connected(httpd_req_t *request)
{
    char byte;
    int received = recv(httpd_req_to_sockfd(request), &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    return received > 0 || (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR));
}

esp_err_t claw_mcp_execute_script(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    (void)properties;
    mcp_call_t *call = claw_mcp_current_call;
    if (!call || !call->script || !call->arguments)
        return ESP_ERR_INVALID_STATE;
    claw_lua_request_t request = {.path = call->script->config.path,
                                  .args_json = call->arguments,
                                  .timeout_ms = call->script->config.timeout_ms,
                                  .timeout_set = true,
                                  .max_inline_result_bytes = MCP_SERVER_INLINE_BYTES};
    call->context =
        (claw_execution_context_t){.source = CLAW_EXECUTION_MCP,
                                   .principal = "mcp-server",
                                   .session_id = call->session->id,
                                   .channel = "mcp",
                                   .correlation_id = call->session->token,
                                   .deadline_us = esp_timer_get_time() + (int64_t)request.timeout_ms * 1000};
    esp_err_t err = claw_lua_runtime_submit(call->server->config.runtime, &request, &call->context, call->job);
    if (err != ESP_OK)
        return err;
    claw_lua_job_snapshot_t snapshot = {0};
    while (true) {
        if (atomic_load(&call->server->stopping) || !client_connected(call->http) ||
            esp_timer_get_time() >= call->context.deadline_us) {
            claw_lua_runtime_cancel(call->server->config.runtime, call->job, &call->context);
            return ESP_ERR_TIMEOUT;
        }
        err = claw_lua_runtime_wait(call->server->config.runtime, call->job, &call->context, MCP_SERVER_POLL_MS,
                                    &snapshot);
        if (err != ESP_OK) {
            claw_lua_runtime_cancel(call->server->config.runtime, call->job, &call->context);
            return err;
        }
        if (claw_lua_job_status_terminal(snapshot.status))
            break;
        claw_lua_runtime_snapshot_free(&snapshot);
    }
    if (!snapshot.json || snapshot.length > MCP_SERVER_INLINE_BYTES + 2048)
        err = ESP_ERR_INVALID_SIZE;
    else {
        err = esp_mcp_tool_result_set_structured_json(result, snapshot.json);
        if (err == ESP_OK)
            err = esp_mcp_tool_result_add_text(result, snapshot.status == CLAW_LUA_JOB_DONE
                                                           ? "Script completed; see structuredContent"
                                                           : "Script failed; see structuredContent");
        if (err == ESP_OK)
            err = esp_mcp_tool_result_set_is_error(result, snapshot.status != CLAW_LUA_JOB_DONE);
    }
    claw_lua_runtime_snapshot_free(&snapshot);
    return err;
}

static esp_err_t http_error(httpd_req_t *request, const char *status, const char *message)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "text/plain");
    return httpd_resp_send(request, message, HTTPD_RESP_USE_STRLEN);
}
static esp_err_t http_invalid_params(mcp_call_t *call, const char *message)
{
    cJSON *id = cJSON_GetObjectItemCaseSensitive(call->request, "id");
    if (!id) {
        httpd_resp_set_status(call->http, "202 Accepted");
        return httpd_resp_send(call->http, NULL, 0);
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *error = root ? cJSON_AddObjectToObject(root, "error") : NULL;
    bool ok = error && cJSON_AddNumberToObject(error, "code", -32602) &&
              cJSON_AddStringToObject(error, "message", message) && cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON *copy = ok ? cJSON_Duplicate(id, true) : NULL;
    if (copy && !cJSON_AddItemToObject(root, "id", copy)) { cJSON_Delete(copy); copy = NULL; }
    char *json = copy ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (!json) return http_error(call->http, "503 Service Unavailable", "No memory");
    httpd_resp_set_type(call->http, "application/json");
    httpd_resp_set_hdr(call->http, "Mcp-Session-Id", call->session->token);
    esp_err_t err = httpd_resp_send(call->http, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return err;
}
static mcp_session_t *http_session(claw_mcp_server_handle_t server, const char *token)
{
    int64_t now = esp_timer_get_time();
    mcp_session_t *found = NULL;
    for (unsigned i = 0; i < MCP_SERVER_MAX_SESSIONS; ++i) {
        mcp_session_t *session = &server->sessions[i];
        if (session->token[0] && now >= session->expires_us) {
            claw_mcp_clear_session(server, session);
        }
        if (token && token[0] && !strcmp(session->token, token))
            found = session;
    }
    return found;
}
static mcp_session_t *http_new_session(claw_mcp_server_handle_t server)
{
    for (unsigned i = 0; i < MCP_SERVER_MAX_SESSIONS; ++i) {
        mcp_session_t *session = &server->sessions[i];
        if (session->token[0])
            continue;
        uint32_t a = esp_random(), b = esp_random();
        session->id = ((uint64_t)a << 32) | b;
        snprintf(session->token, sizeof(session->token), "%08lx%08lx%08lx%08lx", (unsigned long)a, (unsigned long)b,
                 (unsigned long)esp_random(), (unsigned long)esp_random());
        session->expires_us = esp_timer_get_time() + MCP_SERVER_SESSION_TTL_US;
        strcpy(session->protocol, MCP_PROTOCOL_VERSION);
        return session;
    }
    return NULL;
}
static bool http_script_arguments(mcp_call_t *call)
{
    cJSON *params = cJSON_GetObjectItemCaseSensitive(call->request, "params");
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "name"));
    cJSON *args = cJSON_GetObjectItemCaseSensitive(params, "arguments");
    if (!name || (args && !cJSON_IsObject(args)))
        return false;
    for (size_t i = 0; i < call->server->script_count; ++i)
        if (!strcmp(name, call->server->scripts[i].config.name))
            call->script = &call->server->scripts[i];
    if (!call->script)
        return false;
    // The SDK ignores extra fields. Reject them here instead of silently discarding inputs.
    cJSON *property;
    cJSON_ArrayForEach(property, args)
    {
        bool known = false;
        for (size_t i = 0; i < call->script->config.property_count; ++i)
            if (!strcmp(property->string, call->script->config.properties[i]))
                known = true;
        if (!known || !cJSON_IsString(property))
            return false;
        for (cJSON *earlier = args->child; earlier != property; earlier = earlier->next)
            if (!strcmp(earlier->string, property->string))
                return false;
    }
    call->arguments = args ? cJSON_PrintUnformatted(args) : strdup("{}");
    if (!call->arguments)
        return false;
    // SDK 2.0.2's argument parser requires even properties with defaults. Keep
    // original args for Lua and add schema defaults only in the SDK's request copy.
    if (!args)
        args = cJSON_AddObjectToObject(params, "arguments");
    if (!args)
        return false;
    for (size_t i = 0; i < call->script->config.property_count; ++i) {
        const char *property_name = call->script->config.properties[i];
        if (!cJSON_GetObjectItemCaseSensitive(args, property_name) && !cJSON_AddStringToObject(args, property_name, ""))
            return false;
    }
    char *input = cJSON_PrintUnformatted(call->request);
    if (!input || strlen(input) > MCP_SERVER_MAX_INPUT_BYTES) {
        free(input);
        return false;
    }
    free(call->input);
    call->input = input;
    return true;
}

static esp_err_t http_handle(httpd_req_t *request)
{
    claw_mcp_server_handle_t server = request->user_ctx;
    if (atomic_load(&server->stopping))
        return http_error(request, "503 Service Unavailable", "Server is stopping");
    // This LAN service has no browser origin allowlist. Non-browser MCP clients omit Origin.
    if (httpd_req_get_hdr_value_len(request, "Origin"))
        return http_error(request, "403 Forbidden", "Browser origins are not enabled");
    if (request->method == HTTP_GET) {
        httpd_resp_set_hdr(request, "Allow", "POST, DELETE");
        return http_error(request, "405 Method Not Allowed", "GET subscription streams are not supported");
    }
    char token[MCP_SERVER_SESSION_BYTES] = {0};
    size_t token_bytes = httpd_req_get_hdr_value_len(request, "Mcp-Session-Id");
    if (token_bytes >= sizeof(token) ||
        (token_bytes && httpd_req_get_hdr_value_str(request, "Mcp-Session-Id", token, sizeof(token)) != ESP_OK))
        return http_error(request, "400 Bad Request", "Invalid session header");
    mcp_session_t *session = http_session(server, token);
    if (token_bytes && !session)
        return http_error(request, "404 Not Found", "MCP session expired or unknown");
    if (request->method == HTTP_DELETE) {
        if (!session)
            return http_error(request, "400 Bad Request", "MCP session is required");
        claw_mcp_clear_session(server, session);
        httpd_resp_set_status(request, "204 No Content");
        return httpd_resp_send(request, NULL, 0);
    }
    if (!request->content_len || request->content_len > MCP_SERVER_MAX_INPUT_BYTES)
        return http_error(request, "413 Content Too Large", "MCP request exceeds 16 KiB");
    char content_type[64];
    if (httpd_req_get_hdr_value_str(request, "Content-Type", content_type, sizeof(content_type)) != ESP_OK ||
        strncasecmp(content_type, "application/json", 16) || (content_type[16] && content_type[16] != ';'))
        return http_error(request, "415 Unsupported Media Type", "Expected application/json");
    mcp_call_t *call = calloc(1, sizeof(*call));
    if (!call)
        return http_error(request, "503 Service Unavailable", "No memory");
    call->server = server;
    call->http = request;
    call->session = session;
    call->input = malloc(request->content_len + 1);
    const char *failure = "Cannot allocate MCP input";
    esp_err_t err = ESP_FAIL;
    if (!call->input)
        goto done;
    size_t received = 0;
    while (received < request->content_len && !atomic_load(&server->stopping)) {
        int size = httpd_req_recv(request, call->input + received, request->content_len - received);
        if (size <= 0) {
            failure = "Incomplete MCP input";
            goto done;
        }
        received += (size_t)size;
    }
    if (received != request->content_len) {
        failure = "Server is stopping";
        goto done;
    }
    call->input[received] = 0;
    call->request = mcp_protocol_parse_json(call->input, received);
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(call->request, "method"));
    const char *jsonrpc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(call->request, "jsonrpc"));
    if (!cJSON_IsObject(call->request) || !method || !jsonrpc || strcmp(jsonrpc, "2.0")) {
        failure = "Invalid or oversized MCP JSON";
        goto done;
    }
    bool initialize = !strcmp(method, "initialize");
    if (!session && !initialize) {
        failure = "MCP session is required";
        goto done;
    }
    if (!session) {
        session = http_new_session(server);
        call->session = session;
        if (!session) {
            err = http_error(request, "503 Service Unavailable", "MCP session limit reached");
            failure = NULL;
            goto done;
        }
    }
    if (!initialize) {
        char protocol[32];
        if (httpd_req_get_hdr_value_str(request, "MCP-Protocol-Version", protocol, sizeof(protocol)) != ESP_OK ||
            strcmp(protocol, session->protocol)) {
            failure = "MCP-Protocol-Version does not match session";
            goto done;
        }
    }
    if (!strcmp(method, "tools/call") && !http_script_arguments(call)) {
        err = http_invalid_params(call, "Unknown tool or invalid string properties");
        failure = NULL;
        goto done;
    }
    // Do not expose SDK task workers: the scoped callback context is synchronous.
    cJSON *params = cJSON_GetObjectItemCaseSensitive(call->request, "params");
    if (cJSON_GetObjectItemCaseSensitive(params, "task")) {
        err = http_invalid_params(call, "MCP task augmentation is not supported");
        failure = NULL;
        goto done;
    }
    session->expires_us = esp_timer_get_time() + MCP_SERVER_SESSION_TTL_US;
    // Match the existing LAN policy (no auth required); Origin/session checks passed.
    err = esp_mcp_mgr_set_request_context(server->manager, session->token, NULL, true);
    uint16_t response_length = 0;
    if (err == ESP_OK) {
        claw_mcp_current_call = call;
        err = esp_mcp_mgr_req_handle(server->manager, server->endpoint, (const uint8_t *)call->input,
                                     (uint16_t)strlen(call->input), &call->response, &response_length);
        claw_mcp_current_call = NULL;
    }
    (void)esp_mcp_mgr_set_request_context(server->manager, NULL, NULL, false);
    if (err != ESP_OK) {
        failure = "MCP protocol request failed";
        goto done;
    }
    if (initialize && call->response) {
        cJSON *response = mcp_protocol_parse_json((char *)call->response, response_length);
        const char *protocol = cJSON_GetStringValue(
            cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(response, "result"), "protocolVersion"));
        if (protocol && strlen(protocol) < sizeof(session->protocol))
            strcpy(session->protocol, protocol);
        cJSON_Delete(response);
    }
    httpd_resp_set_hdr(request, "Mcp-Session-Id", session->token);
    httpd_resp_set_type(request, "application/json");
    if (!response_length)
        httpd_resp_set_status(request, "202 Accepted");
    err = httpd_resp_send(request, (char *)call->response, response_length);
    failure = NULL;
done:
    claw_mcp_current_call = NULL;
    if (call->response)
        esp_mcp_mgr_req_destroy_response(server->manager, call->response);
    cJSON_Delete(call->request);
    free(call->input);
    free(call->arguments);
    free(call);
    return failure ? http_error(request, "400 Bad Request", failure) : err;
}

static esp_err_t http_init(esp_mcp_mgr_handle_t manager, esp_mcp_transport_handle_t *out)
{
    (void)manager;
    mcp_http_t *http = calloc(1, sizeof(*http));
    *out = (esp_mcp_transport_handle_t)(uintptr_t)http;
    return http ? ESP_OK : ESP_ERR_NO_MEM;
}
static esp_err_t http_start(esp_mcp_transport_handle_t handle, void *config)
{
    mcp_http_t *http = http_from_handle(handle);
    http->server = config;
    httpd_config_t *options = malloc(sizeof(*options));
    if (!options)
        return ESP_ERR_NO_MEM;
    *options = (httpd_config_t)HTTPD_DEFAULT_CONFIG();
    options->server_port = http->server->identity.server_port;
    options->ctrl_port = http->server->identity.ctrl_port;
    options->max_uri_handlers = 3;
    options->stack_size = 12288;
    options->recv_wait_timeout = 2;
    options->send_wait_timeout = 2;
    esp_err_t err = httpd_start(&http->server->http, options);
    free(options);
    return err;
}
static esp_err_t http_stop(esp_mcp_transport_handle_t handle)
{
    mcp_http_t *http = http_from_handle(handle);
    if (!http->server || !http->server->http)
        return ESP_OK;
    esp_err_t err = httpd_stop(http->server->http);
    if (err == ESP_OK)
        http->server->http = NULL;
    return err;
}
static esp_err_t http_delete(esp_mcp_transport_handle_t handle)
{
    esp_err_t err = http_stop(handle);
    if (err == ESP_OK)
        free(http_from_handle(handle));
    return err;
}
static esp_err_t http_config(const void *config, void **out)
{
    *out = (void *)config;
    return config ? ESP_OK : ESP_ERR_INVALID_ARG;
}
static esp_err_t http_config_delete(void *config)
{
    (void)config;
    return ESP_OK;
}
static esp_err_t http_register(esp_mcp_transport_handle_t handle, const char *name, void *ctx)
{
    (void)name;
    (void)ctx;
    claw_mcp_server_handle_t server = http_from_handle(handle)->server;
    const httpd_method_t methods[] = {HTTP_POST, HTTP_GET, HTTP_DELETE};
    for (unsigned i = 0; i < sizeof(methods) / sizeof(*methods); ++i) {
        httpd_uri_t uri = {.uri = server->uri, .method = methods[i], .handler = http_handle, .user_ctx = server};
        esp_err_t err = httpd_register_uri_handler(server->http, &uri);
        if (err != ESP_OK)
            return err;
    }
    return ESP_OK;
}
static esp_err_t http_unregister(esp_mcp_transport_handle_t handle, const char *name)
{
    (void)name;
    claw_mcp_server_handle_t server = http_from_handle(handle)->server;
    return server->http ? httpd_unregister_uri(server->http, server->uri) : ESP_OK;
}
const esp_mcp_transport_t claw_mcp_http_transport = {.init = http_init,
                                                     .deinit = http_delete,
                                                     .start = http_start,
                                                     .stop = http_stop,
                                                     .create_config = http_config,
                                                     .delete_config = http_config_delete,
                                                     .register_endpoint = http_register,
                                                     .unregister_endpoint = http_unregister};
