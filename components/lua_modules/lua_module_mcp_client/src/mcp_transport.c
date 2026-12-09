/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Bounded HTTP/SSE transport for synchronous SDK requests.
#include "mcp_transport.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"

#define MCP_HTTP_HEADER_BYTES 8192
#define MCP_SESSION_ID_BYTES 256
#define MCP_PROTOCOL_BYTES 32
#define MCP_SSE_EVENT_NAME_BYTES 64
#define MCP_BUFFER_INITIAL_BYTES 1024

typedef struct {
    esp_mcp_mgr_handle_t manager;
    lua_mcp_transport_config_t *config; // Borrowed from the Lua call's owning userdata.
    esp_http_client_handle_t client;
    size_t body_bytes, frame_bytes, wire_bytes, header_bytes;
    int expected_id;
    bool expects_response, complete, sse, initializing;
    char session[MCP_SESSION_ID_BYTES];
    char protocol[MCP_PROTOCOL_BYTES];
    char event[MCP_SSE_EVENT_NAME_BYTES];
} mcp_transport_t;

static mcp_transport_t *transport_from_handle(esp_mcp_transport_handle_t handle)
{
    return (mcp_transport_t *)(uintptr_t)handle;
}

static esp_err_t transport_error(mcp_transport_t *transport, const char *code, const char *message)
{
    if (!transport->config->error_code) {
        transport->config->error_code = code;
        transport->config->error_message = message;
    }
    return ESP_FAIL;
}

static bool transport_active(mcp_transport_t *transport)
{
    if (transport->config->error_code) {
        return false;
    }
    if (claw_lua_runtime_stop_requested(transport->config->L)) {
        transport_error(transport, "cancelled", "MCP request stopped");
    } else if (esp_timer_get_time() >= transport->config->deadline_us) {
        transport_error(transport, "timeout", "MCP operation deadline exceeded");
    }
    return !transport->config->error_code;
}

static bool transport_append(mcp_transport_t *transport, claw_lua_buffer_handle_t buffer, size_t *used, const void *data, size_t length)
{
    if (length > transport->config->max_bytes - *used) {
        transport_error(transport, "response_too_large", "MCP response exceeds max_bytes"); return false;
    }
    size_t needed = *used + length + 1;
    if (claw_lua_buffer_capacity(buffer) < needed) {
        size_t capacity = claw_lua_buffer_capacity(buffer) * 2;
        if (capacity < MCP_BUFFER_INITIAL_BYTES) {
            capacity = MCP_BUFFER_INITIAL_BYTES;
        }
        if (capacity < needed) {
            capacity = needed;
        }
        if (capacity > transport->config->max_bytes + 1) {
            capacity = transport->config->max_bytes + 1;
        }
        if (claw_lua_buffer_resize(buffer, capacity) != ESP_OK) {
            transport_error(transport, "no_memory", "MCP response exceeds the shared allocation budget"); return false;
        }
    }
    char *target = claw_lua_buffer_data(buffer);
    if (length) {
        memcpy(target + *used, data, length);
    }
    *used += length;
    target[*used] = 0;
    return true;
}

static bool transport_response(mcp_transport_t *transport, const char *json, size_t length)
{
    cJSON *root = mcp_protocol_parse_json(json, length);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root); transport_error(transport, "invalid_response", "MCP response is invalid, too deeply nested, or contains a NUL string"); return false;
    }
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    const cJSON *method = cJSON_GetObjectItemCaseSensitive(root, "method");
    bool matches = !method && cJSON_IsNumber(id) && id->valuedouble == transport->expected_id;
    if (matches && transport->initializing) {
        const cJSON *result = cJSON_GetObjectItemCaseSensitive(root, "result");
        const cJSON *version = cJSON_GetObjectItemCaseSensitive(result, "protocolVersion");
        if (result) {
            const char *name = cJSON_GetStringValue(version);
            if (!name || (strcmp(name, LUA_MCP_PROTOCOL_VERSION) && strcmp(name, "2025-06-18") && strcmp(name, "2025-03-26"))) {
                transport_error(transport, "protocol_version", "MCP server did not negotiate a supported Streamable HTTP version"); matches = false;
            } else {
                strcpy(transport->protocol, name);
            }
        }
    }
    if (!matches && !transport->sse) {
        transport_error(transport, "invalid_response", "MCP response id does not match the request");
    }
    cJSON_Delete(root);
    return matches;
}

static void transport_sse_line(mcp_transport_t *transport, const char *line, size_t length)
{
    if (length && line[length - 1] == '\r') {
        --length;
    }
    if (!length) {
        if (transport->frame_bytes && (!transport->event[0] || !strcmp(transport->event, "message"))) {
            char *frame = claw_lua_buffer_data(transport->config->frame);
            if (frame[transport->frame_bytes - 1] == '\n') {
                frame[--transport->frame_bytes] = 0;
            }
            transport->complete = transport_response(transport, frame, transport->frame_bytes);
        }
        if (!transport->complete) {
            transport->frame_bytes = 0;
        }
        transport->event[0] = 0;
        return;
    }
    if (line[0] == ':') {
        return;
    }
    const char *colon = memchr(line, ':', length);
    size_t field = colon ? (size_t)(colon - line) : length;
    const char *value = colon ? colon + 1 : line + length;
    size_t bytes = length - (size_t)(value - line);
    if (bytes && *value == ' ') {
        ++value;
        --bytes;
    }
    if (field == 4 && !memcmp(line, "data", 4)) {
        if (transport_append(transport, transport->config->frame, &transport->frame_bytes, value, bytes)) {
            transport_append(transport, transport->config->frame, &transport->frame_bytes, "\n", 1);
        }
    } else if (field == 5 && !memcmp(line, "event", 5)) {
        if (bytes >= sizeof(transport->event)) {
            transport_error(transport, "response_too_large", "MCP SSE event name exceeds limit");
        } else {
            memcpy(transport->event, value, bytes);
            transport->event[bytes] = 0;
        }
    }
}

static esp_err_t transport_event(esp_http_client_event_t *event)
{
    mcp_transport_t *transport = event->user_data;
    if (!transport || (event->event_id != HTTP_EVENT_ON_HEADER && event->event_id != HTTP_EVENT_ON_HEADERS_COMPLETE && event->event_id != HTTP_EVENT_ON_DATA)) {
        return ESP_OK;
    }
    if (!transport_active(transport)) {
        esp_http_client_close(event->client);
        return ESP_FAIL;
    }
    if (transport->complete) {
        return ESP_OK;
    }
    if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key && event->header_value) {
        size_t length = strlen(event->header_key) + strlen(event->header_value);
        if (length > MCP_HTTP_HEADER_BYTES - transport->header_bytes) {
            transport_error(transport, "response_too_large", "MCP response headers exceed limit");
        } else {
            transport->header_bytes += length;
        }
        if (!strcasecmp(event->header_key, "Mcp-Session-Id")) {
            size_t bytes = strlen(event->header_value);
            bool safe = bytes > 0 && bytes < sizeof(transport->session);
            for (size_t i = 0; i < bytes; ++i) {
                if ((unsigned char)event->header_value[i] < 0x21 || (unsigned char)event->header_value[i] > 0x7e) {
                    safe = false;
                }
            }
            if (!safe || (transport->session[0] && strcmp(transport->session, event->header_value))) {
                transport_error(transport, "invalid_response", "MCP session header is invalid or changed during an operation");
            } else {
                strcpy(transport->session, event->header_value);
            }
        } else if (!strcasecmp(event->header_key, "Content-Type")) {
            transport->sse = !strncasecmp(event->header_value, "text/event-stream", 17) &&
                             (!event->header_value[17] || event->header_value[17] == ';');
        }
    } else if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
        size_t bytes = (size_t)event->data_len;
        if (bytes > transport->config->max_bytes - transport->wire_bytes) {
            transport_error(transport, "response_too_large", "MCP response exceeds max_bytes");
        } else {
            transport->wire_bytes += bytes;
            if (memchr(event->data, 0, bytes)) {
                transport_error(transport, "invalid_response", "MCP response contains a raw NUL");
            } else if (transport_append(transport, transport->config->body, &transport->body_bytes, event->data, bytes) && transport->sse) {
                char *body = claw_lua_buffer_data(transport->config->body);
                size_t offset = 0;
                while (offset < transport->body_bytes && !transport->complete && !transport->config->error_code) {
                    const char *end = memchr(body + offset, '\n', transport->body_bytes - offset);
                    if (!end) {
                        break;
                    }
                    transport_sse_line(transport, body + offset, (size_t)(end - body) - offset);
                    offset = (size_t)(end - body) + 1;
                }
                memmove(body, body + offset, transport->body_bytes - offset);
                transport->body_bytes -= offset;
                body[transport->body_bytes] = 0;
            }
        }
    }
    if (transport->config->error_code || transport->complete) {
        esp_http_client_close(event->client);
        return ESP_FAIL;
    }
    int64_t remaining = transport->config->deadline_us - esp_timer_get_time();
    if (remaining > 0) {
        esp_http_client_set_timeout_ms(event->client, (int)((remaining + 999) / 1000));
    }
    return ESP_OK;
}

static esp_err_t transport_request(esp_mcp_transport_handle_t handle, const uint8_t *input, uint16_t length)
{
    mcp_transport_t *transport = transport_from_handle(handle);
    if (!transport || !transport->config || !transport_active(transport)) {
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *request = mcp_protocol_parse_json((const char *)input, length);
    if (!cJSON_IsObject(request)) {
        cJSON_Delete(request);
        return transport_error(transport, "invalid_request", "MCP request JSON exceeds protocol limits");
    }
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(request, "id");
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "method"));
    transport->expects_response = id != NULL;
    transport->expected_id = cJSON_IsNumber(id) ? id->valueint : 0;
    transport->initializing = method && !strcmp(method, "initialize");
    cJSON_Delete(request);
    transport->body_bytes = transport->frame_bytes = transport->wire_bytes = transport->header_bytes = 0;
    transport->complete = transport->sse = false;
    transport->event[0] = 0;
    esp_http_client_config_t *config = calloc(1, sizeof(*config));
    if (!config) {
        return transport_error(transport, "no_memory", "Cannot allocate HTTP configuration");
    }
    config->url = transport->config->url;
    config->method = HTTP_METHOD_POST;
    config->timeout_ms = (int)((transport->config->deadline_us - esp_timer_get_time() + 999) / 1000);
    if (config->timeout_ms <= 0) {
        free(config);
        return transport_error(transport, "timeout", "MCP operation deadline exceeded");
    }
    config->disable_auto_redirect = true;
    config->crt_bundle_attach = esp_crt_bundle_attach;
    config->event_handler = transport_event;
    config->user_data = transport;
    transport->client = esp_http_client_init(config);
    free(config);
    if (!transport->client) {
        return transport_error(transport, "no_memory", "Cannot create MCP HTTP client");
    }
    esp_err_t err = esp_http_client_set_header(transport->client, "Content-Type", "application/json");
    if (err == ESP_OK) {
        err = esp_http_client_set_header(transport->client, "Accept", "application/json, text/event-stream");
    }
    if (err == ESP_OK) {
        err = esp_http_client_set_header(transport->client, "MCP-Protocol-Version", transport->protocol);
    }
    if (err == ESP_OK && transport->session[0]) {
        err = esp_http_client_set_header(transport->client, "Mcp-Session-Id", transport->session);
    }
    if (err == ESP_OK) {
        err = esp_http_client_set_post_field(transport->client, (const char *)input, length);
    }
    if (err == ESP_OK) {
        err = esp_http_client_perform(transport->client);
    }
    int status = esp_http_client_get_status_code(transport->client);
    esp_http_client_cleanup(transport->client);
    transport->client = NULL;
    if (!transport_active(transport)) {
        return ESP_FAIL;
    }
    if (status < 200 || status >= 300) {
        return transport_error(transport, "http_error", "MCP HTTP response is not successful; redirects are not followed");
    }
    if (!transport->expects_response) {
        if (err != ESP_OK) {
            return transport_error(transport, "transport_error", "MCP notification delivery failed");
        }
        return ESP_OK;
    }
    if (!transport->sse) {
        if (err != ESP_OK) {
            return transport_error(transport, "transport_error", "MCP HTTP exchange failed");
        }
        const char *body = claw_lua_buffer_data(transport->config->body);
        if (!transport_response(transport, body, transport->body_bytes)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
    } else if (!transport->complete) {
        return transport_error(transport, "invalid_response", "MCP SSE stream ended without a matching response");
    }
    const char *response = claw_lua_buffer_data(transport->sse ? transport->config->frame : transport->config->body);
    size_t response_length = transport->sse ? transport->frame_bytes : transport->body_bytes;
    (void)esp_mcp_mgr_set_request_context(transport->manager, transport->session[0] ? transport->session : NULL, NULL, true);
    // The SDK may synchronously send notifications/initialized here. No HTTP client remains open;
    // its parser owns the response values before entering that recursive transport request.
    err = esp_mcp_mgr_perform_handle(transport->manager, (const uint8_t *)response, (uint16_t)response_length);
    (void)esp_mcp_mgr_set_request_context(transport->manager, NULL, NULL, false);
    return transport->config->error_code ? ESP_FAIL : err;
}

static esp_err_t transport_init(esp_mcp_mgr_handle_t manager, esp_mcp_transport_handle_t *out)
{
    mcp_transport_t *transport = calloc(1, sizeof(*transport));
    if (!transport) {
        return ESP_ERR_NO_MEM;
    }
    transport->manager = manager;
    strcpy(transport->protocol, LUA_MCP_PROTOCOL_VERSION);
    *out = (esp_mcp_transport_handle_t)(uintptr_t)transport;
    return ESP_OK;
}

typedef struct {
    int64_t deadline_us;
    size_t bytes;
} mcp_cleanup_t;
static esp_err_t transport_cleanup_event(esp_http_client_event_t *event)
{
    mcp_cleanup_t *cleanup = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
        cleanup->bytes += event->data_len;
    }
    if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key && event->header_value) {
        cleanup->bytes += strlen(event->header_key) + strlen(event->header_value);
    }
    if (cleanup->bytes > MCP_HTTP_HEADER_BYTES || esp_timer_get_time() >= cleanup->deadline_us) {
        esp_http_client_close(event->client); return ESP_FAIL;
    }
    return ESP_OK;
}

static void transport_release_session(mcp_transport_t *transport)
{
    if (!transport->config || !transport->session[0]) {
        return;
    }
    int64_t remaining = transport->config->deadline_us - esp_timer_get_time();
    if (remaining <= 0 || claw_lua_runtime_stop_requested(transport->config->L)) {
        return;
    }
    // Best-effort DELETE never changes the preceding tool result or extends its deadline.
    if (remaining > 1000000) {
        remaining = 1000000;
    }
    mcp_cleanup_t cleanup = {.deadline_us = esp_timer_get_time() + remaining};
    esp_http_client_config_t *config = calloc(1, sizeof(*config));
    if (!config) {
        return;
    }
    config->url = transport->config->url; config->method = HTTP_METHOD_DELETE;
    config->timeout_ms = (int)((remaining + 999) / 1000); config->disable_auto_redirect = true;
    config->crt_bundle_attach = esp_crt_bundle_attach; config->event_handler = transport_cleanup_event; config->user_data = &cleanup;
    esp_http_client_handle_t client = esp_http_client_init(config); free(config);
    if (client) {
        esp_err_t err = esp_http_client_set_header(client, "Mcp-Session-Id", transport->session);
        if (err == ESP_OK) {
            err = esp_http_client_set_header(client, "MCP-Protocol-Version", transport->protocol);
        }
        if (err == ESP_OK) {
            (void)esp_http_client_perform(client);
        }
        esp_http_client_cleanup(client);
    }
    transport->session[0] = 0;
}

static esp_err_t transport_stop(esp_mcp_transport_handle_t handle)
{
    mcp_transport_t *transport = transport_from_handle(handle);
    if (transport && transport->client) {
        esp_http_client_cleanup(transport->client);
        transport->client = NULL;
    }
    if (transport) {
        transport_release_session(transport);
    }
    return ESP_OK;
}

static esp_err_t transport_delete(esp_mcp_transport_handle_t handle)
{
    transport_stop(handle);
    free(transport_from_handle(handle));
    return ESP_OK;
}

static esp_err_t transport_start(esp_mcp_transport_handle_t handle, void *config)
{
    transport_from_handle(handle)->config = config;
    return ESP_OK;
}

static esp_err_t transport_config(const void *config, void **out)
{
    *out = (void *)config;
    return config ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t transport_config_delete(void *config)
{
    (void)config;
    return ESP_OK;
}

static esp_err_t transport_register(esp_mcp_transport_handle_t handle, const char *name, void *data)
{
    (void)data;
    mcp_transport_t *transport = transport_from_handle(handle);
    return !strcmp(name, transport->config->endpoint) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t transport_unregister(esp_mcp_transport_handle_t handle, const char *name)
{
    (void)handle;
    (void)name;
    return ESP_OK;
}

const esp_mcp_transport_t lua_mcp_transport = {
    .init = transport_init, .deinit = transport_delete, .start = transport_start, .stop = transport_stop,
    .create_config = transport_config, .delete_config = transport_config_delete, .register_endpoint = transport_register,
    .unregister_endpoint = transport_unregister, .request = transport_request,
};
