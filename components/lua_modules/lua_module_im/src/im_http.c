/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Bounded native HTTP response collection and streamed uploads, with sticky cooperative errors.
#include "im_http.h"
#include "claw_http_policy.h"
#include "claw_json.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#define IM_HTTP_HEADER_BYTES 8192
struct im_http_t {
    esp_http_client_config_t config;
    esp_http_client_handle_t client;
    const claw_im_gateway_control_t *control;
    int64_t deadline;
    char *url, *body, *request;
    size_t bytes, capacity, headers, remaining;
    esp_err_t error;
    bool started, streamed;
    char io[IM_HTTP_IO_BYTES];
};
static esp_err_t active(im_http_handle_t t)
{
    if (t->error == ESP_OK) {
        t->error = claw_im_gateway_check_control(t->control);
    }
    if (t->error == ESP_OK && esp_timer_get_time() >= t->deadline) {
        t->error = ESP_ERR_TIMEOUT;
    }
    return t->error;
}

static esp_err_t receive(esp_http_client_event_t *event)
{
    im_http_handle_t t = event->user_data;
    if (event->event_id != HTTP_EVENT_ON_HEADER && event->event_id != HTTP_EVENT_ON_HEADERS_COMPLETE &&
            event->event_id != HTTP_EVENT_ON_DATA) {
        return ESP_OK;
    }
    if (active(t) == ESP_OK && event->event_id == HTTP_EVENT_ON_HEADER) {
        size_t size = (event->header_key ? strnlen(event->header_key, IM_HTTP_HEADER_BYTES + 1) : 0) +
                      (event->header_value ? strnlen(event->header_value, IM_HTTP_HEADER_BYTES + 1) : 0) + 4;
        if (size > IM_HTTP_HEADER_BYTES - t->headers) {
            t->error = ESP_ERR_INVALID_SIZE;
        } else {
            t->headers += size;
        }
    } else if (t->error == ESP_OK && event->event_id == HTTP_EVENT_ON_DATA) {
        if (event->data_len < 0 || (event->data_len && (!event->data || memchr(event->data, 0, event->data_len)))) {
            t->error = ESP_ERR_INVALID_RESPONSE;
        } else if ((size_t)event->data_len > IM_HTTP_RESPONSE_BYTES - t->bytes) {
            t->error = ESP_ERR_INVALID_SIZE;
        } else if (event->data_len > 0) {
            size_t needed = t->bytes + (size_t)event->data_len + 1;
            if (needed > t->capacity) {
                size_t capacity = t->capacity ? t->capacity * 2 : IM_HTTP_IO_BYTES;
                if (capacity < needed) {
                    capacity = needed;
                }
                if (capacity > IM_HTTP_RESPONSE_BYTES + 1) {
                    capacity = IM_HTTP_RESPONSE_BYTES + 1;
                }
                char *next = realloc(t->body, capacity);
                if (!next) {
                    t->error = ESP_ERR_NO_MEM;
                } else {
                    t->body = next;
                    t->capacity = capacity;
                }
            }
            if (t->error == ESP_OK) {
                memcpy(t->body + t->bytes, event->data, event->data_len);
                t->bytes += (size_t)event->data_len;
                t->body[t->bytes] = 0;
            }
        }
    }
    if (t->error != ESP_OK) {
        esp_http_client_close(event->client);
    }
    return t->error;
}

void im_http_delete(im_http_handle_t t)
{
    if (!t) {
        return;
    }
    if (t->client) {
        esp_http_client_cleanup(t->client);
    }
    free(t->url);
    free(t->body);
    free(t->request);
    free(t);
}

esp_err_t im_http_create(const im_http_config_t *config, im_http_handle_t *out)
{
    if (!config || !out || !config->url || strlen(config->url) >= 2048 || !claw_http_url_allowed(config->url, "*")) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    im_http_handle_t t = calloc(1, sizeof(*t));
    if (!t) {
        return ESP_ERR_NO_MEM;
    }
    t->control = config->control;
    t->deadline = esp_timer_get_time() + (int64_t)IM_HTTP_REQUEST_MS * 1000;
    esp_err_t err = active(t);
    if (err == ESP_OK) {
        t->url = strdup(config->url);
        if (!t->url) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        t->config.url = t->url;
        t->config.method = config->method;
        t->config.event_handler = receive;
        t->config.user_data = t;
        t->config.timeout_ms = claw_im_gateway_remaining_ms(t->control, IM_HTTP_SOCKET_MS);
        t->config.buffer_size = IM_HTTP_IO_BYTES;
        t->config.buffer_size_tx = IM_HTTP_IO_BYTES;
        t->config.crt_bundle_attach = esp_crt_bundle_attach;
        t->config.disable_auto_redirect = true;
        if (!t->config.timeout_ms) {
            err = ESP_ERR_TIMEOUT;
        } else if (!(t->client = esp_http_client_init(&t->config))) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err != ESP_OK) {
        im_http_delete(t);
        return err;
    }
    *out = t;
    return ESP_OK;
}

esp_err_t im_http_set_header(im_http_handle_t t, const char *key, const char *value)
{
    if (!t || !key || !*key || !value || strlen(key) > 128 || strlen(value) > IM_HTTP_HEADER_BYTES ||
            strpbrk(key, "\r\n:") || strpbrk(value, "\r\n")) {
        return ESP_ERR_INVALID_ARG;
    }
    if (t->started) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_http_client_set_header(t->client, key, value);
}

static esp_err_t decode(im_http_handle_t t, esp_err_t err, cJSON **out)
{
    if (active(t) != ESP_OK) {
        return t->error;
    }
    if (err != ESP_OK) {
        return err;
    }
    int status = esp_http_client_get_status_code(t->client);
    if (!esp_http_client_is_complete_data_received(t->client)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *root = claw_json_parse_bounded(t->body, t->bytes, IM_HTTP_RESPONSE_BYTES);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out = root;
    return status >= 200 && status < 300 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

esp_err_t im_http_request(im_http_handle_t t, const cJSON *body, cJSON **out)
{
    if (!t || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (t->started) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = active(t);
    if (err != ESP_OK) {
        return err;
    }
    if (body) {
        t->request = cJSON_PrintUnformatted(body);
        if (!t->request) {
            return ESP_ERR_NO_MEM;
        }
        if (strlen(t->request) > IM_HTTP_RESPONSE_BYTES) {
            return ESP_ERR_INVALID_SIZE;
        }
        err = im_http_set_header(t, "Content-Type", "application/json");
        if (err == ESP_OK) {
            err = esp_http_client_set_post_field(t->client, t->request, strlen(t->request));
        }
    }
    if (err != ESP_OK) {
        return err;
    }
    t->started = true;
    return decode(t, esp_http_client_perform(t->client), out);
}

esp_err_t im_http_open(im_http_handle_t t, size_t bytes)
{
    if (!t || bytes > INT_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (t->started) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = active(t);
    if (err != ESP_OK) {
        return err;
    }
    t->started = t->streamed = true;
    t->remaining = bytes;
    return t->error = esp_http_client_open(t->client, (int)bytes);
}

esp_err_t im_http_write(im_http_handle_t t, const void *data, size_t bytes)
{
    if (!t || (!data && bytes)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!t->streamed || bytes > t->remaining) {
        return ESP_ERR_INVALID_STATE;
    }
    const char *p = data;
    while (bytes) {
        esp_err_t err = active(t);
        if (err != ESP_OK) {
            return err;
        }
        int size = bytes > IM_HTTP_IO_BYTES ? IM_HTTP_IO_BYTES : (int)bytes;
        int n = esp_http_client_write(t->client, p, size);
        if (n <= 0 || n > size) {
            return t->error = ESP_FAIL;
        }
        p += n;
        bytes -= n;
        t->remaining -= n;
    }
    return ESP_OK;
}

esp_err_t im_http_read_json(im_http_handle_t t, cJSON **out)
{
    if (!t || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!t->streamed || t->remaining) {
        return ESP_ERR_INVALID_STATE;
    }
    t->streamed = false;
    esp_err_t err = active(t);
    if (err == ESP_OK && esp_http_client_fetch_headers(t->client) < 0) {
        err = ESP_FAIL;
    }
    while (err == ESP_OK && !esp_http_client_is_complete_data_received(t->client)) {
        if ((err = active(t)) != ESP_OK) {
            break;
        }
        // ON_DATA also runs for bytes prefetched during fetch_headers; don't append cached bytes twice.
        int bytes = esp_http_client_read(t->client, t->io, sizeof(t->io));
        if (bytes < 0 || (!bytes && !esp_http_client_is_complete_data_received(t->client))) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    return decode(t, err, out);
}

int im_http_status(im_http_handle_t h)
{
    return h ? esp_http_client_get_status_code(h->client) : 0;
}
