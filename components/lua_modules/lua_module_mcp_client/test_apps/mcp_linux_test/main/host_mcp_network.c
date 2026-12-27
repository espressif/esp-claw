/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Fake network IO, keeping the production SDK manager/engine in the test. */
#include "host_mcp_network.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mcp_mdns.h"
#include "unity.h"

#define MCP_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)

typedef struct {
    esp_http_client_config_t config;
    char *url;
    char *body;
    int status;
    bool closed;
    bool session;
} mcp_http_mock_t;

static atomic_uint s_active;
static atomic_uint s_calls;
static atomic_bool s_paused;
static atomic_bool s_started;
static const char *s_roots[CLAW_PATH_ROOT_MAX];

const char *__real_claw_paths_get(claw_path_root_t root);

const char *__wrap_claw_paths_get(claw_path_root_t root)
{
    if (root >= 0 && root < CLAW_PATH_ROOT_MAX && s_roots[root]) {
        return s_roots[root];
    }
    return __real_claw_paths_get(root);
}

void host_set_path_root(claw_path_root_t root, const char *path)
{
    if (root >= 0 && root < CLAW_PATH_ROOT_MAX) {
        s_roots[root] = path;
    }
}

void __wrap_esp_fill_random(void *data, size_t size)
{
    memset(data, 42, size);
}

void host_http_reset(void)
{
    atomic_store(&s_active, 0);
    atomic_store(&s_calls, 0);
    atomic_store(&s_paused, false);
    atomic_store(&s_started, false);
}

unsigned host_http_calls(void)
{
    return atomic_load(&s_calls);
}

unsigned host_http_active(void)
{
    return atomic_load(&s_active);
}

void host_http_pause(bool value)
{
    atomic_store(&s_started, false);
    atomic_store(&s_paused, value);
}

bool host_http_started(void)
{
    return atomic_load(&s_started);
}

esp_http_client_handle_t __wrap_esp_http_client_init(const esp_http_client_config_t *config)
{
    mcp_http_mock_t *client = calloc(1, sizeof(*client));
    TEST_ASSERT_NOT_NULL(client);
    client->config = *config;
    client->url = strdup(config->url);
    TEST_ASSERT_NOT_NULL(client->url);
    client->status = 200;
    TEST_ASSERT_TRUE(config->disable_auto_redirect);
    atomic_fetch_add(&s_active, 1);
    return (esp_http_client_handle_t)client;
}

esp_err_t __wrap_esp_http_client_cleanup(esp_http_client_handle_t handle)
{
    mcp_http_mock_t *c = (mcp_http_mock_t *)handle;
    free(c->url);
    free(c->body);
    free(c);
    atomic_fetch_sub(&s_active, 1);
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_close(esp_http_client_handle_t handle)
{
    mcp_http_mock_t *c = (mcp_http_mock_t *)handle;
    c->closed = true;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_timeout_ms(esp_http_client_handle_t handle, int timeout)
{
    mcp_http_mock_t *c = (mcp_http_mock_t *)handle;
    TEST_ASSERT_TRUE(timeout > 0);
    c->config.timeout_ms = timeout;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_post_field(esp_http_client_handle_t handle, const char *body, int size)
{
    mcp_http_mock_t *c = (mcp_http_mock_t *)handle;
    free(c->body);
    c->body = strndup(body, (size_t)size);
    TEST_ASSERT_NOT_NULL(c->body);
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_header(esp_http_client_handle_t handle, const char *key, const char *value)
{
    mcp_http_mock_t *c = (mcp_http_mock_t *)handle;
    if (!strcmp(key, "Mcp-Session-Id")) {
        TEST_ASSERT_EQUAL_STRING("session-1", value);
        c->session = true;
    }
    return ESP_OK;
}

int __wrap_esp_http_client_get_status_code(esp_http_client_handle_t handle)
{
    mcp_http_mock_t *c = (mcp_http_mock_t *)handle;
    return c->status;
}

static void emit_http_event(mcp_http_mock_t *c, esp_http_client_event_id_t id, const char *key, const char *value,
                            const char *body, int length)
{
    esp_http_client_event_t e = {
        .event_id = id,
        .client = (esp_http_client_handle_t)c,
        .user_data = c->config.user_data,
        .header_key = (char *)key,
        .header_value = (char *)value,
        .data = (void *)body,
        .data_len = length,
    };
    (void)c->config.event_handler(&e); /* Deliberately ignore callback errors, as SDK transports may do. */
}

esp_err_t __wrap_esp_http_client_perform(esp_http_client_handle_t handle)
{
    mcp_http_mock_t *c = (mcp_http_mock_t *)handle;
    atomic_fetch_add(&s_calls, 1);
    atomic_store(&s_started, true);
    while (atomic_load(&s_paused)) {
        MCP_DELAY_MS(1);
    }
    if (c->config.method == HTTP_METHOD_DELETE) {
        TEST_ASSERT_TRUE(c->session);
        c->status = 204;
        return ESP_OK;
    }
    cJSON *req = cJSON_Parse(c->body);
    TEST_ASSERT_NOT_NULL(req);
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItem(req, "method"));
    TEST_ASSERT_NOT_NULL(method);
    if (!strcmp(method, "notifications/initialized")) {
        TEST_ASSERT_TRUE(c->session);
        c->status = 202;
        cJSON_Delete(req);
        return ESP_OK;
    }
    bool init = !strcmp(method, "initialize");
    if (!init) {
        TEST_ASSERT_TRUE(c->session);
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(root, "id",
                            cJSON_GetObjectItem(req, "id")->valueint + (!init && strstr(c->url, "badid") ? 1 : 0));
    const char *result =
        init ?
        "{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{\"tools\":{}},"
        "\"serverInfo\":{\"name\":\"host\",\"version\":\"1\"}}" :
        (!strcmp(method, "tools/list") ?
         "{\"tools\":[{\"name\":\"echo\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}],"
         "\"nextCursor\":\"next\"}" :
         "{\"content\":[{\"type\":\"text\",\"text\":\"hi\"}],"
         "\"structuredContent\":{\"items\":[],\"value\":null},\"isError\":false}");
    if (init && strstr(c->url, "badproto")) {
        result = "{\"protocolVersion\":\"wrong\"}";
    }
    if (!init && strstr(c->url, "remote")) {
        result = "{\"content\":[{\"type\":\"text\",\"text\":\"failed\"}],\"isError\":true}";
    }
    cJSON *value = cJSON_Parse(result);
    TEST_ASSERT_NOT_NULL(value);
    if (!init && strstr(c->url, "large")) {
        char *big = malloc(40001);
        TEST_ASSERT_NOT_NULL(big);
        memset(big, 'a', 40000);
        big[40000] = 0;
        cJSON_AddStringToObject(value, "big", big);
        free(big);
    }
    if (!init && strstr(c->url, "rpc")) {
        cJSON_Delete(value);
        value = cJSON_Parse("{\"code\":-32602,\"message\":\"invalid args\"}");
        cJSON_AddItemToObject(root, "error", value);
    } else {
        cJSON_AddItemToObject(root, "result", value);
    }
    char *json = cJSON_PrintUnformatted(root);
    TEST_ASSERT_NOT_NULL(json);
    cJSON_Delete(root);
    cJSON_Delete(req);
    if (!init && strstr(c->url, "nul")) {
        free(json);
        json = strdup("{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"x\":\"a\\u0000b\"}}");
        TEST_ASSERT_NOT_NULL(json);
    }
    bool sse = strstr(c->url, "sse") != NULL;
    emit_http_event(c, HTTP_EVENT_ON_HEADER, "Content-Type",
                    sse ? "text/event-stream; charset=utf-8" : "application/json", NULL, 0);
    emit_http_event(c, HTTP_EVENT_ON_HEADER, "Mcp-Session-Id",
                    !init && strstr(c->url, "sessionchange") ? "session-2" : "session-1", NULL, 0);
    if (strstr(c->url, "headers")) {
        for (int i = 0; i < 2000; ++i) {
            emit_http_event(c, HTTP_EVENT_ON_HEADER, "x-test", "abc", NULL, 0);
        }
    }
    if (strstr(c->url, "redirect")) {
        c->status = 302;
    }
    emit_http_event(c, HTTP_EVENT_ON_HEADERS_COMPLETE, NULL, NULL, NULL, 0);
    if (sse) {
        char *framed = NULL;
        TEST_ASSERT_TRUE(asprintf(&framed,
                                  ": keepalive\r\n\r\ndata: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/message\"}"
                                  "\n\nevent: message\ndata: %s\r\n\r\n", json) > 0);
        free(json);
        json = framed;
    }
    size_t length = strlen(json);
    size_t chunk = sse ? 7 : 37;
    for (size_t i = 0; i < length; i += chunk) {
        emit_http_event(c, HTTP_EVENT_ON_DATA, NULL, NULL, json + i,
                        (int)(length - i > chunk ? chunk : length - i));
    }
    free(json);
    return sse && c->closed ? ESP_FAIL : ESP_OK;
}

esp_err_t mcp_mdns_query_devices(mcp_mdns_handle_t handle, uint32_t timeout, bool include_self, cJSON **out)
{
    (void)include_self;
    TEST_ASSERT_TRUE(handle && timeout > 0 && timeout <= 10000);
    *out = cJSON_Parse("{\"devices\":[],\"count\":0}");
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}
