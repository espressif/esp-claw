/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_pkg_http.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"

#define PKG_HTTP_RX_BUFFER     4096
#define PKG_HTTP_TX_BUFFER     1024
#define PKG_HTTP_TIMEOUT_MS    15000
#define PKG_HTTP_MAX_REDIRECTS 5
#define PKG_HTTP_RANGE_SIZE    32
#define PKG_HTTP_USER_AGENT    "esp-claw-pkg/1"

static const char *TAG = "claw_pkg_http";

typedef struct {
    esp_http_client_handle_t client;
    bool connected; // A previous response left the connection open for reuse
    char buffer[PKG_HTTP_RX_BUFFER];
} pkg_http_t;

static bool is_redirect(int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

static void drop_connection(pkg_http_t *http)
{
    esp_http_client_close(http->client);
    http->connected = false;
}

static esp_err_t set_header(esp_http_client_handle_t client, const char *name, const char *value)
{
    if (value) {
        return esp_http_client_set_header(client, name, value);
    }
    esp_err_t err = esp_http_client_delete_header(client, name);
    return err == ESP_ERR_NOT_FOUND ? ESP_OK : err;
}

static esp_err_t prepare(pkg_http_t *http, const claw_pkg_request_t *request)
{
    static const esp_http_client_method_t methods[] = {
        [CLAW_PKG_METHOD_GET] = HTTP_METHOD_GET, [CLAW_PKG_METHOD_POST] = HTTP_METHOD_POST,
        [CLAW_PKG_METHOD_PUT] = HTTP_METHOD_PUT,
    };
    if ((unsigned)request->method >= sizeof(methods) / sizeof(methods[0]) ||
            (request->body && request->body->length > INT_MAX)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!http->client) {
        const esp_http_client_config_t config = {
            .url = request->url,
            .timeout_ms = PKG_HTTP_TIMEOUT_MS,
            .buffer_size = PKG_HTTP_RX_BUFFER,
            .buffer_size_tx = PKG_HTTP_TX_BUFFER,
            .user_agent = PKG_HTTP_USER_AGENT,
            .keep_alive_enable = true,
            .crt_bundle_attach = esp_crt_bundle_attach,
        };
        http->client = esp_http_client_init(&config);
        if (!http->client) {
            return ESP_ERR_NO_MEM;
        }
        http->connected = false;
    } else if (esp_http_client_set_url(http->client, request->url) != ESP_OK) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_http_client_set_method(http->client, methods[request->method]);
    char range[PKG_HTTP_RANGE_SIZE];
    bool ranged = request->method == CLAW_PKG_METHOD_GET && request->offset;
    if (ranged) {
        snprintf(range, sizeof(range), "bytes=%" PRIu64 "-", request->offset);
    }
    // Headers persist on the shared client, so absent ones are removed explicitly.
    esp_err_t err = set_header(http->client, "Range", ranged ? range : NULL);
    if (err == ESP_OK) {
        err = set_header(http->client, "Authorization", request->authorization);
    }
    if (err == ESP_OK) {
        err = set_header(http->client, "Content-Type", request->body ? request->content_type : NULL);
    }
    return err;
}

static esp_err_t send_body(pkg_http_t *http, const claw_pkg_body_t *body)
{
    for (uint64_t sent = 0; sent < body->length;) {
        size_t length = 0;
        esp_err_t err = body->read(body->ctx, http->buffer, sizeof(http->buffer), &length);
        if (err != ESP_OK) {
            return err;
        }
        if (!length || length > body->length - sent) {
            return ESP_ERR_INVALID_SIZE;
        }
        for (size_t offset = 0; offset < length;) {
            int written = esp_http_client_write(http->client, http->buffer + offset, (int)(length - offset));
            if (written <= 0) {
                return ESP_FAIL;
            }
            offset += (size_t)written;
        }
        sent += length;
    }
    return ESP_OK;
}

// Sends the request and follows redirects of plain GETs; returns the final status and content length.
static esp_err_t open_response(pkg_http_t *http, const claw_pkg_request_t *request, int *status, int64_t *length)
{
    const claw_pkg_body_t *body = request->body;
    const bool follow = request->method == CLAW_PKG_METHOD_GET && !request->authorization;
    if (body && http->connected) {
        drop_connection(http); // A streamed body cannot be resent if an idle connection turns out closed.
    }
    for (int redirects = 0;; ++redirects) {
        bool reused = http->connected;
        esp_err_t err = esp_http_client_open(http->client, body ? (int)body->length : 0);
        if (err == ESP_OK && body) {
            err = send_body(http, body);
        }
        int64_t headers = err == ESP_OK ? esp_http_client_fetch_headers(http->client) : -1;
        if (err != ESP_OK || headers < 0) {
            drop_connection(http);
            if (reused) {
                --redirects; // The server closed an idle connection; retry once on a fresh one.
                continue;
            }
            return err != ESP_OK ? err : ESP_FAIL;
        }
        http->connected = true;
        *status = esp_http_client_get_status_code(http->client);
        *length = esp_http_client_is_chunked_response(http->client) ? -1 : headers;
        if (!follow || !is_redirect(*status)) {
            return ESP_OK;
        }
        if (redirects >= PKG_HTTP_MAX_REDIRECTS) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (esp_http_client_flush_response(http->client, NULL) != ESP_OK) {
            drop_connection(http);
        }
        err = esp_http_client_set_redirection(http->client);
        if (err != ESP_OK) {
            return err;
        }
    }
}

static esp_err_t http_perform(void *ctx, const claw_pkg_request_t *request, const claw_pkg_sink_t *sink)
{
    pkg_http_t *http = ctx;
    int status = 0;
    int64_t length = -1;
    esp_err_t err = prepare(http, request);
    if (err == ESP_OK) {
        err = open_response(http, request, &status, &length);
    }
    if (err == ESP_OK) {
        err = sink->begin(sink->ctx, status, length);
    }
    while (err == ESP_OK) {
        int read = esp_http_client_read(http->client, http->buffer, sizeof(http->buffer));
        if (read < 0) {
            err = ESP_FAIL;
        } else if (read == 0) {
            err = esp_http_client_is_complete_data_received(http->client) ? ESP_OK : ESP_FAIL;
            break;
        } else {
            err = sink->data(sink->ctx, http->buffer, (size_t)read);
        }
    }
    if (err != ESP_OK && http->client) {
        ESP_LOGD(TAG, "Request failed: %s", esp_err_to_name(err));
        drop_connection(http); // The body was not drained, so the connection cannot be reused.
    }
    if (request->authorization && http->client) {
        (void)esp_http_client_delete_header(http->client, "Authorization");
    }
    return err;
}

esp_err_t claw_pkg_http_create(claw_pkg_transport_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    pkg_http_t *http = calloc(1, sizeof(*http));
    if (!http) {
        return ESP_ERR_NO_MEM;
    }
    *out = (claw_pkg_transport_t) {
        .perform = http_perform, .ctx = http
    };
    return ESP_OK;
}

void claw_pkg_http_delete(claw_pkg_transport_t *transport)
{
    if (!transport || !transport->ctx) {
        return;
    }
    pkg_http_t *http = transport->ctx;
    if (http->client) {
        esp_http_client_cleanup(http->client);
        http->client = NULL;
    }
    free(http);
    *transport = (claw_pkg_transport_t) {
        0
    };
}
