/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_http.h"
#include "claw_http_policy.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#define WECHAT_HTTP_HEADER_BYTES 8192
#define WECHAT_HTTP_IO_BYTES 2048
#define WECHAT_HTTP_SOCKET_MS 2000
#define WECHAT_HTTP_REQUEST_MS 30000
struct claw_im_wechat_http_t {
    esp_http_client_config_t config;
    esp_http_client_handle_t client;
    const claw_im_gateway_control_t *control;
    claw_im_wechat_http_write_fn write;
    void *write_ctx;
    int64_t deadline;
    uint32_t socket_ms;
    size_t limit, received, capacity, headers, request_headers, remaining;
    char *url, *body, *encrypted_param;
    esp_err_t error;
    bool started, finished;
    unsigned char io[WECHAT_HTTP_IO_BYTES];
};
static esp_err_t active(claw_im_wechat_http_handle_t h)
{
    if (h->error == ESP_OK) {
        h->error = claw_im_gateway_check_control(h->control);
    }
    if (h->error == ESP_OK && esp_timer_get_time() >= h->deadline) {
        h->error = ESP_ERR_TIMEOUT;
    }
    return h->error;
}

static esp_err_t fail(claw_im_wechat_http_handle_t h, esp_err_t error)
{
    if (h->error == ESP_OK) {
        h->error = error;
    }
    if (h->error != ESP_OK && h->client) {
        esp_http_client_close(h->client);
    }
    return h->error;
}

static esp_err_t wait_timeout(claw_im_wechat_http_handle_t h)
{
    if (active(h) != ESP_OK) {
        return fail(h, h->error);
    }
    uint32_t ms = claw_im_gateway_remaining_ms(h->control, h->socket_ms);
    int64_t remaining = (h->deadline - esp_timer_get_time()) / 1000;
    if (remaining <= 0 || !ms) {
        return fail(h, ESP_ERR_TIMEOUT);
    }
    if (remaining < ms) {
        ms = (uint32_t)remaining;
    }
    return fail(h, esp_http_client_set_timeout_ms(h->client, (int)ms));
}

static bool header_value(const char *value, size_t maximum)
{
    if (!value || strnlen(value, maximum + 1) > maximum) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
        if (*p < 0x20 || *p > 0x7e) {
            return false;
        }
    }
    return true;
}

static esp_err_t receive_bytes(claw_im_wechat_http_handle_t h, const unsigned char *bytes, size_t size)
{
    if (size > h->limit - h->received) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (h->write) {
        while (size) {
            if (active(h) != ESP_OK) {
                return h->error;
            }
            size_t n = size > WECHAT_HTTP_IO_BYTES ? WECHAT_HTTP_IO_BYTES : size;
            esp_err_t err = h->write(bytes, n, h->write_ctx);
            if (err != ESP_OK) {
                return err;
            }
            h->received += n;
            bytes += n;
            size -= n;
            if (active(h) != ESP_OK) {
                return h->error;
            }
        }
    } else if (size) {
        size_t needed = h->received + size + 1;
        if (needed > h->capacity) {
            size_t capacity = h->capacity ? h->capacity * 2 : WECHAT_HTTP_IO_BYTES;
            if (capacity < needed) {
                capacity = needed;
            }
            if (capacity > h->limit + 1) {
                capacity = h->limit + 1;
            }
            char *next = realloc(h->body, capacity);
            if (!next) {
                return ESP_ERR_NO_MEM;
            }
            h->body = next;
            h->capacity = capacity;
        }
        memcpy(h->body + h->received, bytes, size);
        h->received += size;
        h->body[h->received] = 0;
    }
    return ESP_OK;
}

static esp_err_t receive(esp_http_client_event_t *event)
{
    claw_im_wechat_http_handle_t h = event->user_data;
    if (event->event_id != HTTP_EVENT_ON_HEADER && event->event_id != HTTP_EVENT_ON_HEADERS_COMPLETE &&
            event->event_id != HTTP_EVENT_ON_DATA) {
        return ESP_OK;
    }
    esp_err_t err = active(h);
    if (err == ESP_OK && event->event_id == HTTP_EVENT_ON_HEADER) {
        if (!event->header_key || !event->header_value) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else {
            size_t bytes = strnlen(event->header_key, WECHAT_HTTP_HEADER_BYTES + 1) +
                           strnlen(event->header_value, WECHAT_HTTP_HEADER_BYTES + 1) + 4;
            if (bytes > WECHAT_HTTP_HEADER_BYTES - h->headers) {
                err = ESP_ERR_INVALID_SIZE;
            } else {
                h->headers += bytes;
                if (!strcasecmp(event->header_key, "x-encrypted-param")) {
                    if (h->encrypted_param || !*event->header_value ||
                            !header_value(event->header_value, CLAW_IM_WECHAT_HTTP_PARAM_BYTES)) {
                        err = ESP_ERR_INVALID_RESPONSE;
                    } else {
                        size_t n = strlen(event->header_value) + 1;
                        h->encrypted_param = malloc(n);
                        if (!h->encrypted_param) {
                            err = ESP_ERR_NO_MEM;
                        } else {
                            memcpy(h->encrypted_param, event->header_value, n);
                        }
                    }
                }
            }
        }
    } else if (err == ESP_OK && event->event_id == HTTP_EVENT_ON_DATA) {
        if (event->data_len < 0 || (event->data_len && !event->data)) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else {
            err = receive_bytes(h, event->data, event->data_len);
        }
    }
    // IDF ignores data/header callback return values; explicitly close on sticky failure.
    return fail(h, err);
}

esp_err_t claw_im_wechat_http_delete(claw_im_wechat_http_handle_t h)
{
    if (h) {
        if (h->client) {
            esp_http_client_cleanup(h->client);
        }
        free(h->url);
        free(h->body);
        free(h->encrypted_param);
        free(h);
    }
    return ESP_OK;
}

esp_err_t claw_im_wechat_http_create(const claw_im_wechat_http_config_t *c, claw_im_wechat_http_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!c || !c->url || strnlen(c->url, CLAW_IM_WECHAT_HTTP_URL_BYTES) == CLAW_IM_WECHAT_HTTP_URL_BYTES ||
            strncmp(c->url, "https://", 8) || !claw_http_url_allowed(c->url, "*") ||
            (c->method != HTTP_METHOD_GET && c->method != HTTP_METHOD_POST) ||
            c->max_response_bytes > CLAW_IM_WECHAT_HTTP_MAX_BYTES || c->timeout_ms > CLAW_IM_WECHAT_HTTP_MAX_TIMEOUT_MS) {
        return ESP_ERR_INVALID_ARG;
    }
    claw_im_wechat_http_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    uint32_t timeout = c->timeout_ms ? c->timeout_ms : WECHAT_HTTP_REQUEST_MS;
    h->deadline = esp_timer_get_time() + (int64_t)timeout * 1000;
    h->socket_ms = c->long_poll ? timeout : WECHAT_HTTP_SOCKET_MS;
    h->limit = c->max_response_bytes ? c->max_response_bytes : CLAW_IM_WECHAT_HTTP_JSON_BYTES;
    h->control = c->control;
    h->write = c->write;
    h->write_ctx = c->write_ctx;
    esp_err_t err = active(h);
    if (err == ESP_OK) {
        size_t n = strlen(c->url) + 1;
        h->url = malloc(n);
        if (!h->url) {
            err = ESP_ERR_NO_MEM;
        } else {
            memcpy(h->url, c->url, n);
        }
    }
    if (err == ESP_OK) {
        h->config.url = h->url;
        h->config.method = c->method;
        h->config.timeout_ms = claw_im_gateway_remaining_ms(h->control, h->socket_ms);
        if (h->config.timeout_ms > (int)timeout) {
            h->config.timeout_ms = timeout;
        }
        h->config.buffer_size = h->config.buffer_size_tx = WECHAT_HTTP_IO_BYTES;
        h->config.event_handler = receive;
        h->config.user_data = h;
        h->config.crt_bundle_attach = esp_crt_bundle_attach;
        h->config.disable_auto_redirect = true;
        if (!h->config.timeout_ms) {
            err = ESP_ERR_TIMEOUT;
        } else if (!(h->client = esp_http_client_init(&h->config))) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err != ESP_OK) {
        claw_im_wechat_http_delete(h);
        return err;
    }
    *out = h;
    return ESP_OK;
}

esp_err_t claw_im_wechat_http_set_header(claw_im_wechat_http_handle_t h, const char *key, const char *value)
{
    if (!h || !key || !*key || !header_value(key, 128) || !header_value(value, WECHAT_HTTP_HEADER_BYTES)) {
        return ESP_ERR_INVALID_ARG;
    }
    for (const unsigned char *p = (const unsigned char *)key; *p; p++) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
                strchr("!#$%&'*+-.^_`|~", *p))) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (h->started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (active(h) != ESP_OK) {
        return h->error;
    }
    size_t n = strlen(key) + strlen(value) + 4;
    if (n > WECHAT_HTTP_HEADER_BYTES - h->request_headers) {
        return fail(h, ESP_ERR_INVALID_SIZE);
    }
    esp_err_t err = esp_http_client_set_header(h->client, key, value);
    if (err == ESP_OK) {
        h->request_headers += n;
    }
    return fail(h, err);
}

esp_err_t claw_im_wechat_http_open(claw_im_wechat_http_handle_t h, size_t bytes)
{
    if (!h || bytes > CLAW_IM_WECHAT_HTTP_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (h->started) {
        return ESP_ERR_INVALID_STATE;
    }
    h->started = true;
    h->remaining = bytes;
    esp_err_t err = wait_timeout(h);
    if (err == ESP_OK) {
        err = esp_http_client_open(h->client, (int)bytes);
    }
    return fail(h, err);
}

esp_err_t claw_im_wechat_http_write(claw_im_wechat_http_handle_t h, const void *bytes, size_t size)
{
    if (!h || (!bytes && size)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!h->started || h->finished || size > h->remaining) {
        return ESP_ERR_INVALID_STATE;
    }
    const char *p = bytes;
    while (size) {
        if (wait_timeout(h) != ESP_OK) {
            return h->error;
        }
        int n = size > WECHAT_HTTP_IO_BYTES ? WECHAT_HTTP_IO_BYTES : (int)size;
        int count = esp_http_client_write(h->client, p, n);
        if (count <= 0 || count > n) {
            return fail(h, ESP_FAIL);
        }
        p += count;
        size -= count;
        h->remaining -= count;
    }
    return fail(h, active(h));
}

esp_err_t claw_im_wechat_http_finish(claw_im_wechat_http_handle_t h, claw_im_wechat_http_result_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!h->started || h->finished || h->remaining) {
        return ESP_ERR_INVALID_STATE;
    }
    h->finished = true;
    esp_err_t err = wait_timeout(h);
    if (err == ESP_OK && esp_http_client_fetch_headers(h->client) < 0) {
        err = ESP_FAIL;
    }
    while (err == ESP_OK && !esp_http_client_is_complete_data_received(h->client)) {
        if ((err = wait_timeout(h)) != ESP_OK) {
            break;
        }
        // Read events include prefetched bytes; never append returned buffer contents a second time.
        int bytes = esp_http_client_read(h->client, (char *)h->io, sizeof(h->io));
        if (bytes < 0 || (!bytes && !esp_http_client_is_complete_data_received(h->client))) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (active(h) != ESP_OK) {
        err = h->error;
    }
    out->status = esp_http_client_get_status_code(h->client);
    if (err == ESP_OK &&
            (!esp_http_client_is_complete_data_received(h->client) || out->status < 200 || out->status >= 300)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err == ESP_OK) {
        out->body = h->body;
        out->body_bytes = h->received;
        out->encrypted_param = h->encrypted_param;
        h->body = h->encrypted_param = NULL;
    }
    return fail(h, err);
}

esp_err_t claw_im_wechat_http_request(claw_im_wechat_http_handle_t h, const void *body, size_t size,
                                      claw_im_wechat_http_result_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (!body && size) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = claw_im_wechat_http_open(h, size);
    if (err == ESP_OK) {
        err = claw_im_wechat_http_write(h, body, size);
    }
    if (err == ESP_OK) {
        err = claw_im_wechat_http_finish(h, out);
    }
    return err;
}
