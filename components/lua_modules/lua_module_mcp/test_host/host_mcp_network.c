/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Fake network IO, keeping the production SDK manager/engine in the test.
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "host_sdk.h"
#include "claw_task.h"
#include "esp_http_client.h"
#include "mcp_mdns.h"

struct host_http_t {
    esp_http_client_config_t config;
    char *url, *body;
    int status;
    bool closed, session;
};
static atomic_uint active, calls;
static atomic_bool paused, started;
void esp_fill_random(void *data, size_t size)
{
    memset(data, 42, size);
}

unsigned host_http_calls(void)
{
    return atomic_load(&calls);
}

unsigned host_http_active(void)
{
    return atomic_load(&active);
}

void host_http_pause(bool value)
{
    atomic_store(&started, false);
    atomic_store(&paused, value);
}

bool host_http_started(void)
{
    return atomic_load(&started);
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, unsigned stack, void *ctx, unsigned priority, TaskHandle_t *out)
{
    (void)name; (void)stack; (void)priority; return claw_task_create(NULL, fn, ctx, out);
}

void vTaskDelete(TaskHandle_t task)
{
    claw_task_delete(task);
}

esp_err_t esp_crt_bundle_attach(void *unused)
{
    (void)unused;
    return ESP_OK;
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    struct host_http_t *client = calloc(1, sizeof(*client)); assert(client);
    client->config = *config; client->url = strdup(config->url); client->status = 200;
    assert(config->disable_auto_redirect); atomic_fetch_add(&active, 1); return client;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    free(c->url);
    free(c->body);
    free(c);
    atomic_fetch_sub(&active, 1);
    return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    c->closed = true;
    return ESP_OK;
}

esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t c, int timeout)
{
    assert(timeout > 0);
    c->config.timeout_ms = timeout;
    return ESP_OK;
}

esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *body, int size)
{
    free(c->body);
    c->body = strndup(body, size);
    return ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    if (!strcmp(key, "Mcp-Session-Id")) {
        assert(!strcmp(value, "session-1"));
        c->session = true;
    } return ESP_OK;
}

int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    return c->status;
}

static void event(esp_http_client_handle_t c, esp_http_client_event_id_t id, const char *key, const char *value, const char *body, int length)
{
    esp_http_client_event_t e = {.event_id = id, .client = c, .user_data = c->config.user_data, .header_key = key, .header_value = value, .data = (void*)body, .data_len = length};
    (void)c->config.event_handler(&e); // Deliberately ignore callback errors, as SDK transports may do.
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t c)
{
    atomic_fetch_add(&calls, 1); atomic_store(&started, true); while (atomic_load(&paused)) {
        usleep(1000);
    }
    if (c->config.method == HTTP_METHOD_DELETE) {
        assert(c->session);
        c->status = 204;
        return ESP_OK;
    }
    cJSON *req = cJSON_Parse(c->body); assert(req);
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItem(req, "method")); assert(method);
    if (!strcmp(method, "notifications/initialized")) {
        assert(c->session);
        c->status = 202;
        cJSON_Delete(req);
        return ESP_OK;
    }
    bool init = !strcmp(method, "initialize");
    if (!init) {
        assert(c->session);
    }
    cJSON *root = cJSON_CreateObject(); cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(root, "id", cJSON_GetObjectItem(req, "id")->valueint + (!init && strstr(c->url, "badid") ? 1 : 0));
    const char *result = init ? "{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"host\",\"version\":\"1\"}}" :
                         !strcmp(method, "tools/list") ? "{\"tools\":[{\"name\":\"echo\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}],\"nextCursor\":\"next\"}" :
                         "{\"content\":[{\"type\":\"text\",\"text\":\"hi\"}],\"structuredContent\":{\"items\":[],\"value\":null},\"isError\":false}";
    if (init && strstr(c->url, "badproto")) {
        result = "{\"protocolVersion\":\"wrong\"}";
    }
    if (!init && strstr(c->url, "remote")) {
        result = "{\"content\":[{\"type\":\"text\",\"text\":\"failed\"}],\"isError\":true}";
    }
    cJSON *value = cJSON_Parse(result); assert(value);
    if (!init && strstr(c->url, "large")) {
        char *big = malloc(40001);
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
    char *json = cJSON_PrintUnformatted(root); assert(json); cJSON_Delete(root); cJSON_Delete(req);
    if (!init && strstr(c->url, "nul")) {
        free(json);
        json = strdup("{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"x\":\"a\\u0000b\"}}");
    }
    bool sse = strstr(c->url, "sse") != NULL;
    event(c, HTTP_EVENT_ON_HEADER, "Content-Type", sse ? "text/event-stream; charset=utf-8" : "application/json", NULL, 0);
    event(c, HTTP_EVENT_ON_HEADER, "Mcp-Session-Id", !init && strstr(c->url, "sessionchange") ? "session-2" : "session-1", NULL, 0);
    if (strstr(c->url, "headers")) {
        for (int i = 0; i < 2000; ++i) {
            event(c, HTTP_EVENT_ON_HEADER, "x-test", "abc", NULL, 0);
        }
    }
    if (strstr(c->url, "redirect")) {
        c->status = 302;
    }
    event(c, HTTP_EVENT_ON_HEADERS_COMPLETE, NULL, NULL, NULL, 0);
    if (sse) {
        char *framed;
        assert(asprintf(&framed, ": keepalive\r\n\r\ndata: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/message\"}\n\nevent: message\ndata: %s\r\n\r\n", json) > 0);
        free(json);
        json = framed;
    }
    size_t length = strlen(json), chunk = sse ? 7 : 37;
    for (size_t i = 0; i < length; i += chunk) {
        event(c, HTTP_EVENT_ON_DATA, NULL, NULL, json + i, (int)(length - i > chunk ? chunk : length - i));
    }
    free(json); return sse && c->closed ? ESP_FAIL : ESP_OK;
}
#ifndef HOST_REAL_MDNS
esp_err_t mcp_mdns_query_devices(mcp_mdns_handle_t handle, uint32_t timeout, bool include_self, cJSON **out)
{
    (void)include_self; assert(handle && timeout > 0 && timeout <= 10000); *out = cJSON_Parse("{\"devices\":[],\"count\":0}"); return *out ? ESP_OK : ESP_ERR_NO_MEM;
}
#endif
