/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mcp_http_fake.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mcp_mdns.h"

#define MCP_FAKE_SESSION          "session-1"
#define MCP_FAKE_OTHER_SESSION    "session-2"
#define MCP_FAKE_SESSION_HEADER   "Mcp-Session-Id"
#define MCP_FAKE_LARGE_BYTES      40000
#define MCP_FAKE_HEADER_FLOOD     2000
#define MCP_FAKE_SSE_CHUNK        7
#define MCP_FAKE_JSON_CHUNK       37
#define MCP_FAKE_MDNS_MAX_WAIT_MS 10000
// esp_http_client has no named statuses for these.
#define MCP_FAKE_STATUS_ACCEPTED   202
#define MCP_FAKE_STATUS_NO_CONTENT 204

#define MCP_FAKE_INIT_RESULT \
    "{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"fake\",\"version\":\"1\"}}"
#define MCP_FAKE_LIST_RESULT \
    "{\"tools\":[{\"name\":\"echo\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}],\"nextCursor\":\"next\"}"
#define MCP_FAKE_CALL_RESULT \
    "{\"content\":[{\"type\":\"text\",\"text\":\"hi\"}],\"structuredContent\":{\"items\":[],\"value\":null},\"isError\":false}"
#define MCP_FAKE_REMOTE_RESULT "{\"content\":[{\"type\":\"text\",\"text\":\"failed\"}],\"isError\":true}"
#define MCP_FAKE_RPC_ERROR     "{\"code\":-32602,\"message\":\"invalid args\"}"
#define MCP_FAKE_NUL_RESPONSE  "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"x\":\"a\\u0000b\"}}"
#define MCP_FAKE_SSE_FRAME \
    ": keepalive\r\n\r\ndata: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/message\"}\n\nevent: message\ndata: %s\r\n\r\n"

typedef struct {
    esp_http_client_config_t config;
    char *url;
    char *body;
    int status;
    bool closed;
    bool session;
} mcp_fake_client_t;

typedef struct {
    atomic_uint active;
    atomic_uint calls;
    atomic_bool paused;
    atomic_bool started;
} mcp_fake_server_t;

static mcp_fake_server_t s_server;

void mcp_http_fake_reset(void)
{
    atomic_store(&s_server.calls, 0);
    atomic_store(&s_server.paused, false);
    atomic_store(&s_server.started, false);
}

unsigned mcp_http_fake_calls(void)
{
    return atomic_load(&s_server.calls);
}

unsigned mcp_http_fake_active(void)
{
    return atomic_load(&s_server.active);
}

void mcp_http_fake_pause(bool paused)
{
    atomic_store(&s_server.started, false);
    atomic_store(&s_server.paused, paused);
}

bool mcp_http_fake_started(void)
{
    return atomic_load(&s_server.started);
}

static bool url_has(const mcp_fake_client_t *client, const char *fault)
{
    return strstr(client->url, fault) != NULL;
}

static void emit(mcp_fake_client_t *client, esp_http_client_event_id_t id, const char *key, const char *value, const char *data, int length)
{
    esp_http_client_event_t event = {
        .event_id = id, .client = (esp_http_client_handle_t)client, .user_data = client->config.user_data,
        .header_key = (char *)key, .header_value = (char *)value, .data = (void *)data, .data_len = length,
    };
    // Callback errors are ignored on purpose, as SDK transports may do.
    (void)client->config.event_handler(&event);
}

static char *build_response(const mcp_fake_client_t *client, const cJSON *request, bool init)
{
    cJSON *root = cJSON_CreateObject();
    assert(root);
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    int id = cJSON_GetObjectItem(request, "id")->valueint;
    cJSON_AddNumberToObject(root, "id", id + (!init && url_has(client, "badid") ? 1 : 0));
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItem(request, "method"));
    const char *result = init ? MCP_FAKE_INIT_RESULT : !strcmp(method, "tools/list") ? MCP_FAKE_LIST_RESULT : MCP_FAKE_CALL_RESULT;
    if (init && url_has(client, "badproto")) {
        result = "{\"protocolVersion\":\"wrong\"}";
    }
    if (!init && url_has(client, "remote")) {
        result = MCP_FAKE_REMOTE_RESULT;
    }
    cJSON *value = cJSON_Parse(!init && url_has(client, "rpc") ? MCP_FAKE_RPC_ERROR : result);
    assert(value);
    if (!init && url_has(client, "large")) {
        char *big = malloc(MCP_FAKE_LARGE_BYTES + 1);
        assert(big);
        memset(big, 'a', MCP_FAKE_LARGE_BYTES);
        big[MCP_FAKE_LARGE_BYTES] = '\0';
        cJSON_AddStringToObject(value, "big", big);
        free(big);
    }
    cJSON_AddItemToObject(root, !init && url_has(client, "rpc") ? "error" : "result", value);
    char *printed = cJSON_PrintUnformatted(root);
    assert(printed);
    cJSON_Delete(root);
    // Callers free() the response, while cJSON may use its own allocator hooks.
    char *json = strdup(!init && url_has(client, "nul") ? MCP_FAKE_NUL_RESPONSE : printed);
    assert(json);
    cJSON_free(printed);
    return json;
}

esp_http_client_handle_t __wrap_esp_http_client_init(const esp_http_client_config_t *config)
{
    mcp_fake_client_t *client = calloc(1, sizeof(*client));
    assert(client && config->disable_auto_redirect);
    client->config = *config;
    client->url = strdup(config->url);
    assert(client->url);
    client->status = HttpStatus_Ok;
    atomic_fetch_add(&s_server.active, 1);
    return (esp_http_client_handle_t)client;
}

esp_err_t __wrap_esp_http_client_cleanup(esp_http_client_handle_t handle)
{
    mcp_fake_client_t *client = (mcp_fake_client_t *)handle;
    free(client->url);
    free(client->body);
    free(client);
    atomic_fetch_sub(&s_server.active, 1);
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_close(esp_http_client_handle_t handle)
{
    ((mcp_fake_client_t *)handle)->closed = true;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_timeout_ms(esp_http_client_handle_t handle, int timeout_ms)
{
    assert(timeout_ms > 0);
    ((mcp_fake_client_t *)handle)->config.timeout_ms = timeout_ms;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_post_field(esp_http_client_handle_t handle, const char *data, int len)
{
    mcp_fake_client_t *client = (mcp_fake_client_t *)handle;
    free(client->body);
    client->body = strndup(data, len);
    assert(client->body);
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_header(esp_http_client_handle_t handle, const char *key, const char *value)
{
    if (!strcmp(key, MCP_FAKE_SESSION_HEADER)) {
        assert(!strcmp(value, MCP_FAKE_SESSION));
        ((mcp_fake_client_t *)handle)->session = true;
    }
    return ESP_OK;
}

int __wrap_esp_http_client_get_status_code(esp_http_client_handle_t handle)
{
    return ((mcp_fake_client_t *)handle)->status;
}

esp_err_t __wrap_esp_http_client_perform(esp_http_client_handle_t handle)
{
    mcp_fake_client_t *client = (mcp_fake_client_t *)handle;
    atomic_fetch_add(&s_server.calls, 1);
    atomic_store(&s_server.started, true);
    while (atomic_load(&s_server.paused)) {
        vTaskDelay(1);
    }
    if (client->config.method == HTTP_METHOD_DELETE) {
        assert(client->session);
        client->status = MCP_FAKE_STATUS_NO_CONTENT;
        return ESP_OK;
    }
    cJSON *request = cJSON_Parse(client->body);
    assert(request);
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItem(request, "method"));
    assert(method);
    if (!strcmp(method, "notifications/initialized")) {
        assert(client->session);
        client->status = MCP_FAKE_STATUS_ACCEPTED;
        cJSON_Delete(request);
        return ESP_OK;
    }
    bool init = !strcmp(method, "initialize");
    assert(init || client->session);
    char *json = build_response(client, request, init);
    cJSON_Delete(request);

    bool sse = url_has(client, "sse");
    emit(client, HTTP_EVENT_ON_HEADER, "Content-Type", sse ? "text/event-stream; charset=utf-8" : "application/json", NULL, 0);
    emit(client, HTTP_EVENT_ON_HEADER, MCP_FAKE_SESSION_HEADER, !init && url_has(client, "sessionchange") ? MCP_FAKE_OTHER_SESSION : MCP_FAKE_SESSION, NULL, 0);
    if (url_has(client, "headers")) {
        for (int i = 0; i < MCP_FAKE_HEADER_FLOOD; ++i) {
            emit(client, HTTP_EVENT_ON_HEADER, "x-test", "abc", NULL, 0);
        }
    }
    if (url_has(client, "redirect")) {
        client->status = HttpStatus_Found;
    }
    emit(client, HTTP_EVENT_ON_HEADERS_COMPLETE, NULL, NULL, NULL, 0);
    if (sse) {
        char *framed = NULL;
        assert(asprintf(&framed, MCP_FAKE_SSE_FRAME, json) > 0);
        free(json);
        json = framed;
    }
    size_t length = strlen(json);
    size_t chunk = sse ? MCP_FAKE_SSE_CHUNK : MCP_FAKE_JSON_CHUNK;
    for (size_t i = 0; i < length; i += chunk) {
        emit(client, HTTP_EVENT_ON_DATA, NULL, NULL, json + i, (int)(length - i > chunk ? chunk : length - i));
    }
    free(json);
    return sse && client->closed ? ESP_FAIL : ESP_OK;
}

esp_err_t __wrap_mcp_mdns_query_devices(mcp_mdns_handle_t handle, uint32_t timeout_ms, bool include_self, cJSON **out_root)
{
    (void)include_self;
    assert(handle && timeout_ms > 0 && timeout_ms <= MCP_FAKE_MDNS_MAX_WAIT_MS);
    *out_root = cJSON_Parse("{\"devices\":[],\"count\":0}");
    return *out_root ? ESP_OK : ESP_ERR_NO_MEM;
}
