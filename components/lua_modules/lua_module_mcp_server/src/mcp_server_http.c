/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Small Streamable HTTP binding; no SDK workers or callback-global state.
#include "mcp_server_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mcp_protocol.h"

#define MCP_SERVER_HTTP_STACK_BYTES (12 * 1024)

void claw_mcp_context(const mcp_session_t *session, claw_execution_context_t *out)
{
    *out = (claw_execution_context_t) {
        .source = CLAW_EXECUTION_MCP, .approval_policy = CLAW_APPROVAL_DENY, .principal = "mcp-server",
        .session_id = session->id, .channel = "mcp", .correlation_id = session->token
    };
}

static esp_err_t http_error(httpd_req_t *request, const char *status, const char *message)
{
    httpd_resp_set_status(request, status);
    return httpd_resp_send(request, message, HTTPD_RESP_USE_STRLEN);
}

static cJSON *rpc_error(int code, const char *message)
{
    cJSON *error = cJSON_CreateObject();
    if (!error || !cJSON_AddNumberToObject(error, "code", code) || !cJSON_AddStringToObject(error, "message", message)) {
        cJSON_Delete(error); return NULL;
    }
    return error;
}

static esp_err_t rpc_send(httpd_req_t *request, const cJSON *id, cJSON *value, bool failed)
{
    cJSON *response = cJSON_CreateObject();
    cJSON *copy = id ? cJSON_Duplicate(id, true) : cJSON_CreateNull();
    bool ok = response && value && copy && cJSON_AddStringToObject(response, "jsonrpc", "2.0");
    if (ok) {
        cJSON_AddItemToObjectCS(response, "id", copy);
        copy = NULL;
        cJSON_AddItemToObjectCS(response, failed ? "error" : "result", value);
        value = NULL;
    }
    char *text = ok ? cJSON_PrintUnformatted(response) : NULL;
    cJSON_Delete(response); cJSON_Delete(copy); cJSON_Delete(value);
    if (!text) {
        return http_error(request, "503 Service Unavailable", "No memory");
    }
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(request, text, HTTPD_RESP_USE_STRLEN);
    free(text);
    return err;
}

static bool protocol_valid(const char *protocol)
{
    return protocol && (!strcmp(protocol, "2025-03-26") || !strcmp(protocol, "2025-06-18") || !strcmp(protocol, "2025-11-25"));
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
        if (token && token[0] && !strcmp(session->token, token)) {
            found = session;
        }
    }
    return found;
}

static mcp_session_t *http_new_session(claw_mcp_server_handle_t server, const char *protocol)
{
    for (unsigned i = 0; i < MCP_SERVER_MAX_SESSIONS; ++i) {
        mcp_session_t *session = &server->sessions[i];
        if (session->token[0]) {
            continue;
        }
        uint32_t a = esp_random(), b = esp_random();
        session->id = ((uint64_t)a << 32) | b;
        snprintf(session->token, sizeof(session->token), "%08lx%08lx%08lx%08lx", (unsigned long)a, (unsigned long)b,
                 (unsigned long)esp_random(), (unsigned long)esp_random());
        session->expires_us = esp_timer_get_time() + MCP_SERVER_SESSION_TTL_US;
        strcpy(session->protocol, protocol_valid(protocol) ? protocol : MCP_PROTOCOL_VERSION);
        return session;
    }
    return NULL;
}

static cJSON *initialize_result(const mcp_session_t *session, bool development)
{
    cJSON *result = cJSON_CreateObject();
    cJSON *info = result ? cJSON_AddObjectToObject(result, "serverInfo") : NULL;
    cJSON *capabilities = result ? cJSON_AddObjectToObject(result, "capabilities") : NULL;
    bool ok = info && capabilities && cJSON_AddStringToObject(result, "protocolVersion", session->protocol) &&
              cJSON_AddStringToObject(info, "name", "esp-claw") && cJSON_AddStringToObject(info, "version", esp_app_get_description()->version) &&
              cJSON_AddObjectToObject(capabilities, "tools");
#if CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT
    if (development) {
        ok = ok && cJSON_AddObjectToObject(capabilities, "resources");
    }
    ok = ok && cJSON_AddStringToObject(result, "instructions", development ? MCP_SERVER_GUIDE :
                                       "Exported Lua tools return Runtime snapshots. Nonterminal status is acceptance; use explicitly configured reader exports to inspect or cancel jobs. Keep the MCP session; DELETE cancels its jobs.");
#else
    (void)development;
    ok = ok && cJSON_AddStringToObject(result, "instructions",
                                       "Exported Lua tools return Runtime snapshots. Nonterminal status is acceptance; use explicitly configured reader exports to inspect or cancel jobs. Keep the MCP session; DELETE cancels its jobs.");
#endif
    if (!ok) {
        cJSON_Delete(result);
        return NULL;
    }
    return result;
}
#if CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT
#define MCP_RESOURCE_MAX_BYTES (32 * 1024)
#define LUA_DOC_PREFIX "espclaw://lua/docs/"
#define APP_DOC_PREFIX "espclaw://app/"

static cJSON *resources_list(bool apps, bool templates)
{
    if (templates) {
        return cJSON_Parse("{\"resourceTemplates\":["
                           "{\"uriTemplate\":\"espclaw://lua/docs/{module}\",\"name\":\"Lua module reference (up to 32 KiB)\",\"mimeType\":\"text/markdown\"},"
                           "{\"uriTemplate\":\"espclaw://lua/docs/{module}/sections\",\"name\":\"Lua API section list\",\"mimeType\":\"application/json\"},"
                           "{\"uriTemplate\":\"espclaw://lua/docs/{module}/sections/{section}\",\"name\":\"Lua API section\",\"mimeType\":\"text/markdown\"}]}");
    }
    return cJSON_Parse(apps ?
                       "{\"resources\":[{\"uri\":\"espclaw://lua/guide\",\"name\":\"Lua development guide\",\"mimeType\":\"text/markdown\"},"
                       "{\"uri\":\"espclaw://app/quickstart\",\"name\":\"Upload-ready photo App quickstart\",\"mimeType\":\"application/json\"},"
                       "{\"uri\":\"espclaw://app/spec\",\"name\":\"App package specification\",\"mimeType\":\"text/markdown\"},"
                       "{\"uri\":\"espclaw://app/guide\",\"name\":\"App development guide\",\"mimeType\":\"text/markdown\"},"
                       "{\"uri\":\"espclaw://app/example\",\"name\":\"Lua App starter example\",\"mimeType\":\"text/x-lua\"}]}" :
                       "{\"resources\":[{\"uri\":\"espclaw://lua/guide\",\"name\":\"Lua development guide\",\"mimeType\":\"text/markdown\"}]}");
}

static cJSON *resource_query(claw_mcp_server_handle_t server, const char *uri, const char **mime)
{
    cJSON *args = cJSON_CreateObject(), *value = NULL;
    if (!args) {
        return NULL;
    }
    if (!strncmp(uri, LUA_DOC_PREFIX, sizeof(LUA_DOC_PREFIX) - 1)) {
        const char *name = uri + sizeof(LUA_DOC_PREFIX) - 1;
        const char *suffix = strchr(name, '/');
        size_t length = suffix ? (size_t)(suffix - name) : strlen(name);
        char *module = length && length <= 63 ? strndup(name, length) : NULL;
        bool ok = module && cJSON_AddStringToObject(args, "module", module);
        free(module);
        if (suffix && !strcmp(suffix, "/sections")) {
            *mime = "application/json";
            ok = ok && cJSON_AddStringToObject(args, "kind", "sections");
        } else {
            ok = ok && cJSON_AddStringToObject(args, "kind", "doc");
            if (suffix) {
                ok = ok && !strncmp(suffix, "/sections/", strlen("/sections/"));
                if (ok) {
                    const char *section = suffix + strlen("/sections/");
                    ok = *section && strlen(section) <= 95 && !strchr(section, '/') &&
                         cJSON_AddStringToObject(args, "section", section);
                }
            }
        }
        if (ok) {
            value = claw_mcp_reference_query(args, MCP_RESOURCE_MAX_BYTES);
        }
    } else if (server->config.apps && !strncmp(uri, APP_DOC_PREFIX, sizeof(APP_DOC_PREFIX) - 1)) {
        const char *topic = uri + sizeof(APP_DOC_PREFIX) - 1;
        if (!strcmp(topic, "quickstart")) {
            *mime = "application/json";
        }
        if (!strcmp(topic, "example")) {
            *mime = "text/x-lua";
        }
        if ((!strcmp(topic, "quickstart") || !strcmp(topic, "spec") || !strcmp(topic, "guide") || !strcmp(topic, "example")) &&
                cJSON_AddStringToObject(args, "topic", topic)) {
            value = claw_mcp_app_reference(server, args);
        }
    }
    cJSON_Delete(args);
    return value;
}

static cJSON *resource_read(claw_mcp_server_handle_t server, const cJSON *params)
{
    const char *uri = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "uri"));
    if (!uri) {
        return NULL;
    }
    const char *mime = "text/markdown", *text = NULL;
    char *json = NULL;
    cJSON *value = NULL;
    if (!strcmp(uri, "espclaw://lua/guide")) {
        text = MCP_SERVER_GUIDE;
    } else {
        value = resource_query(server, uri, &mime);
        if (value && !cJSON_HasObjectItem(value, "error") && !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(value, "has_more"))) {
            if (!strcmp(mime, "application/json")) {
                text = json = cJSON_PrintUnformatted(value);
            } else {
                text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "text"));
            }
        }
    }
    cJSON *result = text ? cJSON_CreateObject() : NULL;
    cJSON *contents = result ? cJSON_AddArrayToObject(result, "contents") : NULL;
    cJSON *item = contents ? cJSON_CreateObject() : NULL;
    if (!item || !cJSON_AddStringToObject(item, "uri", uri) || !cJSON_AddStringToObject(item, "mimeType", mime) ||
            !cJSON_AddStringToObject(item, "text", text)) {
        cJSON_Delete(item);
        cJSON_Delete(result);
        result = NULL;
    } else {
        cJSON_AddItemToArray(contents, item);
    }
    cJSON_Delete(value);
    free(json);
    return result;
}
#endif

static esp_err_t http_handle(httpd_req_t *request)
{
    claw_mcp_server_handle_t server = request->user_ctx;
    if (atomic_load(&server->stopping)) {
        return http_error(request, "503 Service Unavailable", "Server stopping");
    }
    if (httpd_req_get_hdr_value_len(request, "Origin")) {
        return http_error(request, "403 Forbidden", "Browser origins disabled");
    }
    if (request->method == HTTP_GET) {
        httpd_resp_set_hdr(request, "Allow", "POST, DELETE");
        return http_error(request, "405 Method Not Allowed", "Use bounded JSON requests");
    }
    char token[MCP_SERVER_SESSION_BYTES] = {0};
    size_t token_bytes = httpd_req_get_hdr_value_len(request, "Mcp-Session-Id");
    if (token_bytes >= sizeof(token) || (token_bytes && httpd_req_get_hdr_value_str(request, "Mcp-Session-Id", token, sizeof(token)) != ESP_OK)) {
        return http_error(request, "400 Bad Request", "Invalid session header");
    }
    mcp_session_t *session = http_session(server, token);
    if (token_bytes && !session) {
        return http_error(request, "404 Not Found", "Unknown or expired session");
    }
    if (request->method == HTTP_DELETE) {
        if (!session) {
            return http_error(request, "400 Bad Request", "Session required");
        }
        claw_mcp_clear_session(server, session);
        httpd_resp_set_status(request, "204 No Content");
        return httpd_resp_send(request, NULL, 0);
    }
    if (!request->content_len || request->content_len > MCP_SERVER_MAX_INPUT_BYTES) {
        return http_error(request, "413 Content Too Large", "Request exceeds 16 KiB");
    }
    char type[32];
    if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
            strncasecmp(type, "application/json", 16) || (type[16] && type[16] != ';')) {
        return http_error(request, "415 Unsupported Media Type", "Expected application/json");
    }
    char *body = malloc(request->content_len + 1);
    if (!body) {
        return http_error(request, "503 Service Unavailable", "No memory");
    }
    size_t received = 0;
    while (received < request->content_len && !atomic_load(&server->stopping)) {
        int size = httpd_req_recv(request, body + received, request->content_len - received);
        if (size <= 0) {
            break;
        }
        received += size;
    }
    cJSON *root = received == request->content_len ? mcp_protocol_parse_json(body, received) : NULL;
    free(body);
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "method"));
    const char *jsonrpc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "jsonrpc"));
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(root, "params");
    cJSON *result = NULL;
    bool failed = false;
    if (!cJSON_IsObject(root) || !method || !jsonrpc || strcmp(jsonrpc, "2.0") ||
            (id && !cJSON_IsString(id) && !cJSON_IsNumber(id))) {
        result = rpc_error(root ? -32600 : -32700, root ? "Invalid Request" : "Parse error"); failed = true;
    } else if (!strcmp(method, "initialize")) {
        const char *protocol = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "protocolVersion"));
        if (!id || !cJSON_IsObject(params)) {
            result = rpc_error(-32602, "Initialize params required");
            failed = true;
        } else {
            if (!session) {
                session = http_new_session(server, protocol);
            }
            if (!session) {
                cJSON_Delete(root);
                return http_error(request, "503 Service Unavailable", "Session capacity reached");
            }
            result = initialize_result(session, server->config.development_enabled);
        }
    } else if (!strcmp(method, "server/discover")) {
        // Let newer clients detect this deliberately bounded 2025 profile.
        result = rpc_error(-32601, "This server supports the 2025 initialize lifecycle"); failed = true;
    } else if (!session) {
        cJSON_Delete(root); return http_error(request, "400 Bad Request", "Initialize first");
    } else {
        char version[32];
        if (httpd_req_get_hdr_value_str(request, "MCP-Protocol-Version", version, sizeof(version)) != ESP_OK || strcmp(version, session->protocol)) {
            cJSON_Delete(root); return http_error(request, "400 Bad Request", "Protocol version mismatch");
        }
        session->expires_us = esp_timer_get_time() + MCP_SERVER_SESSION_TTL_US;
        if (!strcmp(method, "notifications/initialized") && !id) {
            session->initialized = true;
        } else if (!session->initialized) {
            result = rpc_error(-32000, "Session not initialized");
            failed = true;
        } else if (!strcmp(method, "tools/list")) {
            result = claw_mcp_tools_list(server);
        } else if (!strcmp(method, "tools/call")) {
            const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "name"));
            const cJSON *args = cJSON_GetObjectItemCaseSensitive(params, "arguments");
            if (!id || !name || (args && !cJSON_IsObject(args)) || cJSON_GetObjectItemCaseSensitive(params, "task")) {
                result = rpc_error(-32602, "Expected tool name and object arguments; MCP Tasks not advertised"); failed = true;
            } else {
                result = claw_mcp_tools_call(server, session, name, args);
                if (!result) {
                    result = rpc_error(-32602, "Unknown tool or invalid arguments");
                    failed = true;
                }
            }
#if CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT
        } else if (server->config.development_enabled && (!strcmp(method, "resources/list") || !strcmp(method, "resources/templates/list"))) {
            result = resources_list(server->config.apps != NULL, !strcmp(method, "resources/templates/list"));
        } else if (server->config.development_enabled && !strcmp(method, "resources/read")) {
            result = resource_read(server, params);
            if (!result) {
                result = rpc_error(-32602, "Unknown, oversized or unreadable resource; use the module sections resource or lua.reference pagination");
                failed = true;
            }
#endif
        } else if (!strcmp(method, "ping")) {
            result = cJSON_CreateObject();
        } else {
            result = rpc_error(-32601, "Method not found");
            failed = true;
        }
    }
    if (session) {
        httpd_resp_set_hdr(request, "Mcp-Session-Id", session->token);
    }
    esp_err_t err;
    if (!id && cJSON_IsObject(root) && method && jsonrpc && !strcmp(jsonrpc, "2.0")) {
        cJSON_Delete(result); httpd_resp_set_status(request, "202 Accepted"); err = httpd_resp_send(request, NULL, 0);
    } else {
        err = rpc_send(request, id, result, failed);
    }
    cJSON_Delete(root);
    return err;
}

esp_err_t claw_mcp_http_start(claw_mcp_server_handle_t server)
{
    httpd_config_t *options = malloc(sizeof(*options));
    if (!options) {
        return ESP_ERR_NO_MEM;
    }
    *options = (httpd_config_t)HTTPD_DEFAULT_CONFIG();
    options->server_port = server->identity.server_port;
    options->ctrl_port = server->identity.ctrl_port;
    options->max_uri_handlers = 3;
    options->stack_size = MCP_SERVER_HTTP_STACK_BYTES;
    if (server->config.http_stack_in_psram) {
        options->task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    }
    options->recv_wait_timeout = 2;
    options->send_wait_timeout = 2;
    esp_err_t err = httpd_start(&server->http, options);
    free(options);
    const httpd_method_t methods[] = {HTTP_POST, HTTP_GET, HTTP_DELETE};
    for (unsigned i = 0; err == ESP_OK && i < sizeof(methods) / sizeof(*methods); ++i) {
        const httpd_uri_t uri = {.uri = server->uri, .method = methods[i], .handler = http_handle, .user_ctx = server};
        err = httpd_register_uri_handler(server->http, &uri);
    }
    return err;
}
