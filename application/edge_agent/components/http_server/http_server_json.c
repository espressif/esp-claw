/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"
#include "claw_json.h"

#include <stdlib.h>
#include <string.h>

esp_err_t http_server_send_embedded_file(httpd_req_t *req,
                                         const uint8_t *start,
                                         const uint8_t *end,
                                         const char *content_type)
{
    size_t content_len = (size_t)(end - start);
    httpd_resp_set_type(req, content_type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");

    while (content_len > 0) {
        size_t chunk_len = content_len < HTTP_SERVER_SCRATCH_SIZE ? content_len : HTTP_SERVER_SCRATCH_SIZE;
        esp_err_t err = httpd_resp_send_chunk(req, (const char *)start, chunk_len);
        if (err != ESP_OK) {
            return err;
        }
        start += chunk_len;
        content_len -= chunk_len;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

void http_server_json_add_string(cJSON *root, const char *key, const char *value)
{
    cJSON_AddStringToObject(root, key, value ? value : "");
}

#define HTTP_JSON_CHUNK_BYTES 512
#define HTTP_JSON_MAX_DEPTH 32
typedef struct {
    httpd_req_t *req;
    size_t used;
    char bytes[HTTP_JSON_CHUNK_BYTES];
} json_stream_t;
static esp_err_t json_write(json_stream_t *stream, const char *bytes, size_t size)
{
    while (size) {
        size_t take = sizeof(stream->bytes) - stream->used;
        if (take > size) {
            take = size;
        }
        memcpy(stream->bytes + stream->used, bytes, take);
        stream->used += take; bytes += take; size -= take;
        if (stream->used == sizeof(stream->bytes)) {
            esp_err_t err = httpd_resp_send_chunk(stream->req, stream->bytes, stream->used);
            if (err != ESP_OK) {
                return err;
            }
            stream->used = 0;
        }
    }
    return ESP_OK;
}

static esp_err_t json_string(json_stream_t *stream, const char *text)
{
    esp_err_t err = json_write(stream, "\"", 1);
    const char *begin = text ? text : "";
    const char *cursor = begin;
    while (err == ESP_OK && *cursor) {
        unsigned char value = (unsigned char) * cursor;
        if (value < 32 || value == '"' || value == '\\') {
            err = json_write(stream, begin, cursor - begin);
            if (err != ESP_OK) {
                break;
            }
            if (value < 32) {
                static const char hex[] = "0123456789abcdef";
                char escaped[] = {'\\', 'u', '0', '0', hex[value >> 4], hex[value & 15]};
                err = json_write(stream, escaped, sizeof(escaped));
            } else {
                char escaped[] = {'\\', (char)value};
                err = json_write(stream, escaped, sizeof(escaped));
            }
            begin = cursor + 1;
        }
        ++cursor;
    }
    if (err == ESP_OK) {
        err = json_write(stream, begin, cursor - begin);
    }
    return err == ESP_OK ? json_write(stream, "\"", 1) : err;
}

static esp_err_t json_value(json_stream_t *stream, const cJSON *value, unsigned depth)
{
    if (!value || depth > HTTP_JSON_MAX_DEPTH) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cJSON_IsString(value)) {
        return json_string(stream, value->valuestring);
    }
    bool object = cJSON_IsObject(value);
    if (object || cJSON_IsArray(value)) {
        esp_err_t err = json_write(stream, object ? "{" : "[", 1);
        const cJSON *child;
        cJSON_ArrayForEach(child, value) {
            if (err != ESP_OK) {
                break;
            }
            if (child != value->child) {
                err = json_write(stream, ",", 1);
            }
            if (err == ESP_OK && object) {
                err = json_string(stream, child->string);
                if (err == ESP_OK) {
                    err = json_write(stream, ":", 1);
                }
            }
            if (err == ESP_OK) {
                err = json_value(stream, child, depth + 1);
            }
        }
        return err == ESP_OK ? json_write(stream, object ? "}" : "]", 1) : err;
    }
    // Numeric/boolean/null leaves fit a fixed buffer; large text is streamed above.
    char scalar[32];
    if (!cJSON_PrintPreallocated((cJSON *)value, scalar, sizeof(scalar), false)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return json_write(stream, scalar, strlen(scalar));
}

esp_err_t http_server_send_json_response(httpd_req_t *req, cJSON *root)
{
    json_stream_t *stream = calloc(1, sizeof(*stream));
    if (!stream || !root) {
        free(stream); cJSON_Delete(root);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    stream->req = req;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    esp_err_t err = json_value(stream, root, 0);
    if (err == ESP_OK && stream->used) {
        err = httpd_resp_send_chunk(req, stream->bytes, stream->used);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    cJSON_Delete(root);
    free(stream);
    return err;
}

#define HTTP_JSON_BODY_MAX_BYTES 8192
#define HTTP_JSON_BODY_RECV_RETRIES 1

esp_err_t http_server_read_body(httpd_req_t *req, size_t max_bytes, char **out_body)
{
    if (!req || !out_body) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_body = NULL;
    if (req->content_len <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((size_t)req->content_len > max_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }

    size_t length = (size_t)req->content_len;
    char *body = malloc(length + 1);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }

    size_t received = 0;
    int timeouts = 0;
    while (received < length) {
        int ret = httpd_req_recv(req, body + received, length - received);
        if (ret == HTTPD_SOCK_ERR_TIMEOUT && timeouts < HTTP_JSON_BODY_RECV_RETRIES) {
            ++timeouts;
            continue;
        }
        if (ret <= 0) {
            free(body);
            body = NULL;
            return (ret == HTTPD_SOCK_ERR_TIMEOUT) ? ESP_ERR_TIMEOUT : ESP_FAIL;
        }
        timeouts = 0;
        received += (size_t)ret;
    }
    body[length] = '\0';
    *out_body = body;
    return ESP_OK;
}

esp_err_t http_server_parse_json_body(httpd_req_t *req, cJSON **out_root)
{
    if (!out_root || req->content_len <= 0 || req->content_len > HTTP_JSON_BODY_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }

    char *body = NULL;
    esp_err_t err = http_server_read_body(req, HTTP_JSON_BODY_MAX_BYTES, &body);
    if (err != ESP_OK) {
        return err;
    }

    cJSON *root = claw_json_parse_bounded(body, req->content_len, HTTP_JSON_BODY_MAX_BYTES);
    free(body);
    if (!root) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    *out_root = root;
    return ESP_OK;
}

void http_server_json_read_string(cJSON *root, const char *key, char *buffer, size_t buffer_size)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsString(item)) {
        strlcpy(buffer, item->valuestring, buffer_size);
    }
}
