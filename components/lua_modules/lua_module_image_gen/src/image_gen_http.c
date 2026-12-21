/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "image_gen_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "cJSON.h"
#include "claw_utils_file.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"

static const char *TAG = "image_gen_http";

#define IMAGE_GEN_HTTP_IO_CHUNK_BYTES        4096U
#define IMAGE_GEN_HTTP_MAX_META_JSON_BYTES   (64U * 1024U)
#define IMAGE_GEN_HTTP_MAX_ERROR_BODY_BYTES  (16U * 1024U)
#define IMAGE_GEN_HTTP_MAX_HEADER_BYTES      8192U
#define IMAGE_GEN_HTTP_MAX_URL_BYTES         4096U
#define IMAGE_GEN_B64_DECODE_IN_BYTES        1024U
#define IMAGE_GEN_B64_DECODE_OUT_BYTES       768U

/* --- Deadline and auth helpers --- */

static uint32_t compute_remaining_ms(int64_t deadline_us,
                                     uint32_t max_timeout_ms,
                                     uint32_t (*remaining_fn)(void *ctx, uint32_t maximum),
                                     bool (*stop_fn)(void *ctx),
                                     void *ctx)
{
    if (stop_fn && stop_fn(ctx)) {
        return 0;
    }
    int64_t left_us = deadline_us - esp_timer_get_time();
    if (left_us <= 0) {
        return 0;
    }
    uint32_t local_ms = (uint32_t)((left_us + 999) / 1000);
    if (local_ms > max_timeout_ms) {
        local_ms = max_timeout_ms;
    }
    if (remaining_fn) {
        uint32_t host_ms = remaining_fn(ctx, local_ms);
        if (host_ms < local_ms) {
            local_ms = host_ms;
        }
    }
    return local_ms;
}

static esp_err_t set_deadline_or_cancel_error(image_gen_error_t *err,
                                              bool (*stop_fn)(void *ctx),
                                              void *ctx,
                                              const char *timeout_msg)
{
    if (stop_fn && stop_fn(ctx)) {
        image_gen_error_set(err, "cancelled", "Image generation cancelled");
        return ESP_ERR_INVALID_STATE;
    }
    image_gen_error_set(err, "timeout", "%s", timeout_msg);
    return ESP_ERR_TIMEOUT;
}

static char *build_auth_header(const char *auth_type, const char *api_key)
{
    const char *kind = (auth_type && auth_type[0]) ? auth_type : "bearer";
    if (!api_key || !api_key[0] || strcmp(kind, "none") == 0) {
        return NULL;
    }
    if (strcmp(kind, "api-key") == 0) {
        return strdup(api_key);
    }
    return image_gen_format("Bearer %s", api_key);
}

static const char *auth_header_name(const char *auth_type, const char *api_key_header_name)
{
    if (auth_type && strcmp(auth_type, "api-key") == 0) {
        return (api_key_header_name && api_key_header_name[0]) ? api_key_header_name : "X-API-Key";
    }
    return "Authorization";
}

static void set_http_provider_error(image_gen_error_t *err, const char *body, int status_code)
{
    if (!body || !body[0]) {
        image_gen_error_set(err, "provider_error", "HTTP %d", status_code);
        return;
    }
    cJSON *root = cJSON_Parse(body);
    if (!root) {
        image_gen_error_set(err, "provider_error", "HTTP %d: %.160s", status_code, body);
        return;
    }
    cJSON *error_obj = cJSON_GetObjectItemCaseSensitive(root, "error");
    cJSON *msg = cJSON_IsObject(error_obj) ? cJSON_GetObjectItemCaseSensitive(error_obj, "message") : NULL;
    if (!cJSON_IsString(msg)) {
        msg = cJSON_GetObjectItemCaseSensitive(root, "message");
    }
    if (cJSON_IsString(msg) && msg->valuestring && msg->valuestring[0]) {
        image_gen_error_set(err, "provider_error", "HTTP %d: %s", status_code, msg->valuestring);
    } else {
        image_gen_error_set(err, "provider_error", "HTTP %d: %.160s", status_code, body);
    }
    cJSON_Delete(root);
}

/* --- Dynamic small buffer for non-image JSON metadata / error bodies --- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    size_t limit;
} small_buf_t;

static esp_err_t small_buf_init(small_buf_t *buf, size_t initial, size_t limit)
{
    memset(buf, 0, sizeof(*buf));
    buf->data = calloc(1, initial);
    if (!buf->data) {
        return ESP_ERR_NO_MEM;
    }
    buf->cap = initial;
    buf->limit = limit;
    return ESP_OK;
}

static esp_err_t small_buf_append(small_buf_t *buf, const char *src, size_t n)
{
    if (n == 0) {
        return ESP_OK;
    }
    if (n > buf->limit - buf->len - 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t needed = buf->len + n + 1;
    if (needed > buf->cap) {
        size_t next = buf->cap;
        while (next < needed) {
            next = (next > buf->limit / 2) ? buf->limit : next * 2;
        }
        char *grown = realloc(buf->data, next);
        if (!grown) {
            return ESP_ERR_NO_MEM;
        }
        buf->data = grown;
        buf->cap = next;
    }
    memcpy(buf->data + buf->len, src, n);
    buf->len += n;
    buf->data[buf->len] = '\0';
    return ESP_OK;
}

static void small_buf_free(small_buf_t *buf)
{
    if (!buf) {
        return;
    }
    free(buf->data);
    memset(buf, 0, sizeof(*buf));
}

/* --- Streaming JSON + base64 decoder for OpenAI Images responses --- */

typedef enum {
    JSON_SCAN_NORMAL = 0,
    JSON_SCAN_STRING,
    JSON_SCAN_STRING_ESC,
    JSON_SCAN_AFTER_KEY_WS,
    JSON_SCAN_AFTER_COLON_WS,
    JSON_SCAN_B64_VALUE,
    JSON_SCAN_B64_ESC,
} json_scan_state_t;

typedef struct {
    json_scan_state_t state;
    small_buf_t meta;
    const char *target_key;
    size_t target_key_len;
    bool require_inline_data;
    bool pending_inline_obj;
    int inline_depth;
    char key_buf[16];
    size_t key_len;
    bool key_overflow;
    bool b64_seen;
    bool b64_streamed;
    bool b64_closed;
    bool b64_skip;          /* Extra base64 entries beyond the first are ignored */
    bool b64_pad_seen;      /* No non-padding base64 characters allowed after '=' */
    const char *temp_path;
    FILE *file;
    size_t max_output_bytes;
    size_t written_bytes;
    void (*on_progress)(void *ctx, size_t bytes);
    void *progress_ctx;
    uint8_t b64_buf[IMAGE_GEN_B64_DECODE_IN_BYTES];
    size_t b64_len;
    esp_err_t error;
    const char *error_code;
    char *error_message;
} b64_json_stream_t;

static void b64_stream_fail(b64_json_stream_t *s, esp_err_t err, const char *code, const char *msg)
{
    if (s->error == ESP_OK) {
        s->error = err;
        s->error_code = code;
        s->error_message = msg ? strdup(msg) : NULL;
    }
}

static void b64_stream_flush_quads(b64_json_stream_t *s, bool final)
{
    if (s->error != ESP_OK || s->b64_skip) {
        return;
    }
    size_t to_decode = final ? s->b64_len : (s->b64_len & ~(size_t)3U);
    if (to_decode == 0) {
        return;
    }
    if (final && (to_decode % 4U) == 1U) {
        b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "Invalid base64 image length");
        return;
    }
    /* Pad final 2- or 3-byte remainder if a provider omits trailing '=' characters. */
    if (final && (to_decode % 4U) != 0U) {
        while ((s->b64_len % 4U) != 0U) {
            s->b64_buf[s->b64_len++] = '=';
        }
        to_decode = s->b64_len;
    }
    uint8_t decoded[IMAGE_GEN_B64_DECODE_OUT_BYTES];
    size_t out_len = 0;
    int rc = mbedtls_base64_decode(decoded, sizeof(decoded), &out_len, s->b64_buf, to_decode);
    if (rc != 0) {
        b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "Failed to decode base64 image payload");
        return;
    }
    if (out_len > s->max_output_bytes - s->written_bytes) {
        b64_stream_fail(s, ESP_ERR_INVALID_SIZE, "too_large", "Generated image exceeds max_bytes limit");
        return;
    }
    if (out_len > 0) {
        if (!s->file) {
            s->file = claw_utils_file_create_exclusive(s->temp_path);
            if (!s->file) {
                b64_stream_fail(s, ESP_FAIL, "write_failed", "Failed to open temporary image output file");
                return;
            }
        }
        if (fwrite(decoded, 1, out_len, s->file) != out_len) {
            b64_stream_fail(s, ESP_FAIL, "write_failed", "Failed to write decoded image data");
            return;
        }
        s->written_bytes += out_len;
        if (s->on_progress) {
            s->on_progress(s->progress_ctx, s->written_bytes);
        }
    }
    size_t leftover = s->b64_len - to_decode;
    if (leftover > 0) {
        memmove(s->b64_buf, s->b64_buf + to_decode, leftover);
    }
    s->b64_len = leftover;
}

static void b64_stream_push_char(b64_json_stream_t *s, uint8_t ch)
{
    if (s->b64_skip || s->error != ESP_OK) {
        return;
    }
    if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
        return;
    }
    if (ch == '=') {
        s->b64_pad_seen = true;
    } else if (s->b64_pad_seen) {
        b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "Unexpected base64 data after padding");
        return;
    }
    s->b64_buf[s->b64_len++] = ch;
    if (s->b64_len >= IMAGE_GEN_B64_DECODE_IN_BYTES) {
        b64_stream_flush_quads(s, false);
    }
}

static void b64_stream_meta_char(b64_json_stream_t *s, char c)
{
    if (s->error != ESP_OK) {
        return;
    }
    esp_err_t err = small_buf_append(&s->meta, &c, 1);
    if (err != ESP_OK) {
        b64_stream_fail(s, err, err == ESP_ERR_NO_MEM ? "no_memory" : "invalid_response",
                        err == ESP_ERR_NO_MEM ? "Out of memory buffering provider response" :
                        "Provider JSON metadata exceeds size limit");
    }
}

static bool is_json_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool key_equals(const b64_json_stream_t *s, const char *lit, size_t len)
{
    return !s->key_overflow && s->key_len == len && memcmp(s->key_buf, lit, len) == 0;
}

static void b64_stream_feed(b64_json_stream_t *s, const char *data, size_t len)
{
    for (size_t i = 0; i < len && s->error == ESP_OK; ++i) {
        char c = data[i];
        if (c == '\0') {
            b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "Embedded NUL byte in provider response");
            break;
        }
        if (!s->target_key) {
            b64_stream_meta_char(s, c);
            continue;
        }
        switch (s->state) {
        case JSON_SCAN_NORMAL:
            b64_stream_meta_char(s, c);
            if (c == '"') {
                s->state = JSON_SCAN_STRING;
                s->key_len = 0;
                s->key_overflow = false;
            } else if (s->inline_depth > 0) {
                if (c == '{') {
                    s->inline_depth++;
                } else if (c == '}') {
                    s->inline_depth--;
                }
            }
            break;

        case JSON_SCAN_STRING:
            b64_stream_meta_char(s, c);
            if (c == '\\') {
                s->state = JSON_SCAN_STRING_ESC;
            } else if (c == '"') {
                if (s->require_inline_data && s->inline_depth == 0 &&
                        (key_equals(s, "inlineData", 10) || key_equals(s, "inline_data", 11))) {
                    s->pending_inline_obj = true;
                    s->state = JSON_SCAN_AFTER_KEY_WS;
                } else if ((!s->require_inline_data || s->inline_depth == 1) &&
                           key_equals(s, s->target_key, s->target_key_len)) {
                    s->pending_inline_obj = false;
                    s->state = JSON_SCAN_AFTER_KEY_WS;
                } else {
                    s->state = JSON_SCAN_NORMAL;
                }
            } else if (!s->key_overflow) {
                if (s->key_len < sizeof(s->key_buf)) {
                    s->key_buf[s->key_len++] = c;
                } else {
                    s->key_overflow = true;
                }
            }
            break;

        case JSON_SCAN_STRING_ESC:
            b64_stream_meta_char(s, c);
            s->key_overflow = true;
            s->state = JSON_SCAN_STRING;
            break;

        case JSON_SCAN_AFTER_KEY_WS:
            b64_stream_meta_char(s, c);
            if (c == ':') {
                s->state = JSON_SCAN_AFTER_COLON_WS;
            } else if (!is_json_ws(c)) {
                s->pending_inline_obj = false;
                if (c == '"') {
                    s->state = JSON_SCAN_STRING;
                    s->key_len = 0;
                    s->key_overflow = false;
                } else {
                    if (s->inline_depth > 0) {
                        if (c == '{') {
                            s->inline_depth++;
                        } else if (c == '}') {
                            s->inline_depth--;
                        }
                    }
                    s->state = JSON_SCAN_NORMAL;
                }
            }
            break;

        case JSON_SCAN_AFTER_COLON_WS:
            b64_stream_meta_char(s, c);
            if (s->pending_inline_obj) {
                if (c == '{') {
                    s->inline_depth = 1;
                    s->pending_inline_obj = false;
                    s->state = JSON_SCAN_NORMAL;
                } else if (!is_json_ws(c)) {
                    s->pending_inline_obj = false;
                    if (c == '"') {
                        s->state = JSON_SCAN_STRING;
                        s->key_len = 0;
                        s->key_overflow = false;
                    } else {
                        s->state = JSON_SCAN_NORMAL;
                    }
                }
            } else if (c == '"') {
                /* Replace the base64 string contents with "" in meta while streaming to file. */
                s->b64_skip = s->b64_seen;
                s->b64_seen = true;
                s->b64_streamed = true;
                s->b64_pad_seen = false;
                s->b64_len = 0;
                s->state = JSON_SCAN_B64_VALUE;
            } else if (!is_json_ws(c)) {
                if (s->inline_depth > 0) {
                    if (c == '{') {
                        s->inline_depth++;
                    } else if (c == '}') {
                        s->inline_depth--;
                    }
                }
                s->state = JSON_SCAN_NORMAL;
            }
            break;

        case JSON_SCAN_B64_VALUE:
            if (c == '\\') {
                s->state = JSON_SCAN_B64_ESC;
            } else if (c == '"') {
                b64_stream_flush_quads(s, true);
                if (!s->b64_skip) {
                    s->b64_closed = true;
                }
                b64_stream_meta_char(s, '"');
                s->state = JSON_SCAN_NORMAL;
            } else {
                b64_stream_push_char(s, (uint8_t)c);
            }
            break;

        case JSON_SCAN_B64_ESC:
            if (c == '/') {
                b64_stream_push_char(s, '/');
            } else if (c == 'n' || c == 'r' || c == 't') {
                /* Ignore escaped whitespace inside base64 payload */
            } else {
                b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response",
                                "Unexpected escape sequence inside b64_json payload");
            }
            s->state = JSON_SCAN_B64_VALUE;
            break;
        }
    }
}

static esp_err_t b64_stream_finish(b64_json_stream_t *s)
{
    if (s->file) {
        int flush_rc = fflush(s->file);
        int sync_rc = (flush_rc == 0) ? fsync(fileno(s->file)) : -1;
        int close_rc = fclose(s->file);
        s->file = NULL;
        if (s->error == ESP_OK && (flush_rc != 0 || sync_rc != 0 || close_rc != 0)) {
            b64_stream_fail(s, ESP_FAIL, "write_failed", "Failed to flush generated image file");
        }
    }
    if (s->error == ESP_OK && s->b64_streamed && (!s->b64_closed || s->written_bytes == 0)) {
        b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "Truncated or empty b64_json image payload");
    }
    return s->error;
}

static void b64_stream_cleanup(b64_json_stream_t *s)
{
    if (s->file) {
        fclose(s->file);
        s->file = NULL;
    }
    small_buf_free(&s->meta);
    free(s->error_message);
    s->error_message = NULL;
}

/* --- Streaming write helpers --- */

static esp_err_t write_all_http(esp_http_client_handle_t client,
                                const char *data,
                                size_t len,
                                int64_t deadline_us,
                                const image_gen_http_post_t *req,
                                image_gen_error_t *err)
{
    size_t sent = 0;
    while (sent < len) {
        uint32_t rem = compute_remaining_ms(deadline_us, req->timeout_ms, req->remaining_ms,
                                            req->stop_requested, req->execution_ctx);
        if (!rem) {
            return set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                                "HTTP request deadline exceeded");
        }
        esp_http_client_set_timeout_ms(client, (int)rem);
        size_t chunk = len - sent;
        if (chunk > IMAGE_GEN_HTTP_IO_CHUNK_BYTES) {
            chunk = IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
        }
        int written = esp_http_client_write(client, data + sent, (int)chunk);
        if (written <= 0) {
            image_gen_error_set(err, "transport_error", "HTTP request write failed");
            return ESP_FAIL;
        }
        sent += (size_t)written;
    }
    return ESP_OK;
}

static esp_err_t write_file_http(esp_http_client_handle_t client,
                                 const char *path,
                                 size_t expected_size,
                                 int64_t deadline_us,
                                 const image_gen_http_post_t *req,
                                 image_gen_error_t *err)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        image_gen_error_set(err, "not_found", "Failed to open input image file");
        return ESP_ERR_NOT_FOUND;
    }
    char *chunk_buf = malloc(IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
    if (!chunk_buf) {
        fclose(file);
        image_gen_error_set(err, "no_memory", "Out of memory allocating upload buffer");
        return ESP_ERR_NO_MEM;
    }
    size_t total = 0;
    esp_err_t ret = ESP_OK;
    while (total < expected_size) {
        size_t want = expected_size - total;
        if (want > IMAGE_GEN_HTTP_IO_CHUNK_BYTES) {
            want = IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
        }
        size_t got = fread(chunk_buf, 1, want, file);
        if (got == 0) {
            image_gen_error_set(err, "write_failed", "Input image file changed during upload");
            ret = ESP_FAIL;
            break;
        }
        ret = write_all_http(client, chunk_buf, got, deadline_us, req, err);
        if (ret != ESP_OK) {
            break;
        }
        total += got;
    }
    free(chunk_buf);
    fclose(file);
    return ret;
}

#define IMAGE_GEN_B64_ENCODE_IN_BYTES 3072U /* Multiple of 3 so intermediate blocks have no '=' padding */
#define IMAGE_GEN_B64_ENCODE_OUT_BYTES 4097U

static esp_err_t write_file_base64_http(esp_http_client_handle_t client,
                                        const char *path,
                                        size_t expected_size,
                                        int64_t deadline_us,
                                        const image_gen_http_post_t *req,
                                        image_gen_error_t *err)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        image_gen_error_set(err, "not_found", "Failed to open input image file");
        return ESP_ERR_NOT_FOUND;
    }
    uint8_t *raw_buf = malloc(IMAGE_GEN_B64_ENCODE_IN_BYTES);
    unsigned char *b64_buf = malloc(IMAGE_GEN_B64_ENCODE_OUT_BYTES);
    if (!raw_buf || !b64_buf) {
        free(b64_buf);
        free(raw_buf);
        fclose(file);
        image_gen_error_set(err, "no_memory", "Out of memory allocating base64 upload buffer");
        return ESP_ERR_NO_MEM;
    }
    size_t total = 0;
    esp_err_t ret = ESP_OK;
    while (total < expected_size) {
        size_t want = expected_size - total;
        if (want > IMAGE_GEN_B64_ENCODE_IN_BYTES) {
            want = IMAGE_GEN_B64_ENCODE_IN_BYTES;
        }
        size_t got = fread(raw_buf, 1, want, file);
        if (got == 0) {
            image_gen_error_set(err, "write_failed", "Input image file changed during upload");
            ret = ESP_FAIL;
            break;
        }
        size_t b64_len = 0;
        if (mbedtls_base64_encode(b64_buf, IMAGE_GEN_B64_ENCODE_OUT_BYTES, &b64_len, raw_buf, got) != 0) {
            image_gen_error_set(err, "write_failed", "Failed to base64-encode input image");
            ret = ESP_FAIL;
            break;
        }
        ret = write_all_http(client, (const char *)b64_buf, b64_len, deadline_us, req, err);
        if (ret != ESP_OK) {
            break;
        }
        total += got;
    }
    free(b64_buf);
    free(raw_buf);
    fclose(file);
    return ret;
}

static size_t format_field_header(char *buf, size_t cap, const char *boundary, const char *name)
{
    int n = snprintf(buf, cap, "--%s\r\nContent-Disposition: form-data; name=\"%s\"\r\n\r\n", boundary, name);
    return n > 0 ? (size_t)n : 0;
}

static size_t format_file_header(char *buf, size_t cap, const char *boundary, const image_gen_form_file_t *file)
{
    int n = snprintf(buf, cap,
                     "--%s\r\nContent-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\nContent-Type: %s\r\n\r\n",
                     boundary, file->field_name, file->filename, file->content_type);
    return n > 0 ? (size_t)n : 0;
}

static esp_err_t calc_multipart_length(const image_gen_http_post_t *req, const char *boundary, size_t *out_len)
{
    size_t total = 0;
    for (size_t i = 0; i < req->field_count; ++i) {
        size_t hdr = format_field_header(NULL, 0, boundary, req->fields[i].name);
        size_t val = strlen(req->fields[i].value);
        if (hdr > SIZE_MAX - total || val > SIZE_MAX - total - hdr || 2U > SIZE_MAX - total - hdr - val) {
            return ESP_ERR_INVALID_SIZE;
        }
        total += hdr + val + 2U;
    }
    for (size_t i = 0; i < req->file_count; ++i) {
        size_t hdr = format_file_header(NULL, 0, boundary, &req->files[i]);
        size_t sz = req->files[i].file_size;
        if (hdr > SIZE_MAX - total || sz > SIZE_MAX - total - hdr || 2U > SIZE_MAX - total - hdr - sz) {
            return ESP_ERR_INVALID_SIZE;
        }
        total += hdr + sz + 2U;
    }
    size_t tail = strlen(boundary) + 6U; /* "--" + boundary + "--\r\n" */
    if (tail > SIZE_MAX - total) {
        return ESP_ERR_INVALID_SIZE;
    }
    total += tail;
    if (total > (size_t)INT_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    *out_len = total;
    return ESP_OK;
}

static esp_err_t send_multipart_body(esp_http_client_handle_t client,
                                     const image_gen_http_post_t *req,
                                     const char *boundary,
                                     int64_t deadline_us,
                                     image_gen_error_t *err)
{
    char header_buf[384];
    for (size_t i = 0; i < req->field_count; ++i) {
        size_t hdr_len = format_field_header(header_buf, sizeof(header_buf), boundary, req->fields[i].name);
        if (hdr_len == 0 || hdr_len >= sizeof(header_buf)) {
            image_gen_error_set(err, "invalid_args", "Multipart field header too long");
            return ESP_ERR_INVALID_SIZE;
        }
        esp_err_t ret = write_all_http(client, header_buf, hdr_len, deadline_us, req, err);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = write_all_http(client, req->fields[i].value, strlen(req->fields[i].value), deadline_us, req, err);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = write_all_http(client, "\r\n", 2, deadline_us, req, err);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    for (size_t i = 0; i < req->file_count; ++i) {
        size_t hdr_len = format_file_header(header_buf, sizeof(header_buf), boundary, &req->files[i]);
        if (hdr_len == 0 || hdr_len >= sizeof(header_buf)) {
            image_gen_error_set(err, "invalid_args", "Multipart file header too long");
            return ESP_ERR_INVALID_SIZE;
        }
        esp_err_t ret = write_all_http(client, header_buf, hdr_len, deadline_us, req, err);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = write_file_http(client, req->files[i].file_path, req->files[i].file_size, deadline_us, req, err);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = write_all_http(client, "\r\n", 2, deadline_us, req, err);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    int tail_len = snprintf(header_buf, sizeof(header_buf), "--%s--\r\n", boundary);
    if (tail_len <= 0 || (size_t)tail_len >= sizeof(header_buf)) {
        image_gen_error_set(err, "invalid_args", "Multipart tail header error");
        return ESP_FAIL;
    }
    return write_all_http(client, header_buf, (size_t)tail_len, deadline_us, req, err);
}

/* --- Public HTTP POST (JSON or streaming multipart) --- */

esp_err_t image_gen_http_post(const image_gen_http_post_t *req,
                              image_gen_http_post_result_t *out_res,
                              image_gen_error_t *err)
{
    if (out_res) {
        memset(out_res, 0, sizeof(*out_res));
    }
    if (!req || !req->url || !out_res || !err) {
        return ESP_ERR_INVALID_ARG;
    }
    bool has_json_stream = (req->json_prefix != NULL && req->json_file_path != NULL && req->json_suffix != NULL);
    bool is_multipart = (req->json_body == NULL && !has_json_stream);
    if ((req->stream_b64_key && !req->temp_output_path) ||
            (!req->json_body && !has_json_stream && !req->fields && !req->files)) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t initial_ms = req->remaining_ms ? req->remaining_ms(req->execution_ctx, req->timeout_ms) : req->timeout_ms;
    if (!initial_ms || (req->stop_requested && req->stop_requested(req->execution_ctx))) {
        return set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                            "HTTP request deadline exceeded");
    }
    int64_t deadline_us = esp_timer_get_time() + (int64_t)initial_ms * 1000;

    char boundary[48] = {0};
    char content_type[96] = {0};
    size_t content_length = 0;

    if (is_multipart) {
        snprintf(boundary, sizeof(boundary), "----ClawImgGen%08x%08x",
                 (unsigned)esp_random(), (unsigned)esp_random());
        snprintf(content_type, sizeof(content_type), "multipart/form-data; boundary=%s", boundary);
        esp_err_t len_err = calc_multipart_length(req, boundary, &content_length);
        if (len_err != ESP_OK) {
            image_gen_error_set(err, "too_large", "Multipart request exceeds size limit");
            return len_err;
        }
    } else if (has_json_stream) {
        snprintf(content_type, sizeof(content_type), "application/json");
        size_t prefix_len = strlen(req->json_prefix);
        size_t suffix_len = strlen(req->json_suffix);
        if (req->json_file_size > (SIZE_MAX - 2U) / 4U * 3U) {
            image_gen_error_set(err, "too_large", "JSON request exceeds size limit");
            return ESP_ERR_INVALID_SIZE;
        }
        size_t b64_len = ((req->json_file_size + 2U) / 3U) * 4U;
        if (prefix_len > SIZE_MAX - b64_len || suffix_len > SIZE_MAX - prefix_len - b64_len ||
                prefix_len + b64_len + suffix_len > (size_t)INT_MAX) {
            image_gen_error_set(err, "too_large", "JSON request exceeds size limit");
            return ESP_ERR_INVALID_SIZE;
        }
        content_length = prefix_len + b64_len + suffix_len;
    } else {
        snprintf(content_type, sizeof(content_type), "application/json");
        content_length = strlen(req->json_body);
        if (content_length > (size_t)INT_MAX) {
            image_gen_error_set(err, "too_large", "JSON request exceeds size limit");
            return ESP_ERR_INVALID_SIZE;
        }
    }

    esp_http_client_config_t *cfg = calloc(1, sizeof(*cfg));
    char *read_buf = malloc(IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
    char *auth_header = NULL;
    esp_http_client_handle_t client = NULL;
    b64_json_stream_t stream = {0};
    small_buf_t error_body = {0};
    esp_err_t ret = ESP_OK;

    if (!cfg || !read_buf) {
        image_gen_error_set(err, "no_memory", "Out of memory allocating HTTP client resources");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    cfg->url = req->url;
    cfg->timeout_ms = (int)initial_ms;
    cfg->disable_auto_redirect = true;
    cfg->buffer_size = IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
    cfg->buffer_size_tx = IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
    cfg->keep_alive_enable = false;
    cfg->crt_bundle_attach = esp_crt_bundle_attach;

    client = esp_http_client_init(cfg);
    if (!client) {
        image_gen_error_set(err, "transport_error", "Failed to create HTTP client");
        ret = ESP_FAIL;
        goto cleanup;
    }

    ESP_GOTO_ON_ERROR(esp_http_client_set_method(client, HTTP_METHOD_POST),
                      cleanup, TAG, "Failed to set HTTP method");
    ESP_GOTO_ON_ERROR(esp_http_client_set_header(client, "Content-Type", content_type),
                      cleanup, TAG, "Failed to set Content-Type");

    auth_header = build_auth_header(req->auth_type, req->api_key);
    if (!auth_header && req->api_key && req->api_key[0] &&
            (!req->auth_type || strcmp(req->auth_type, "none") != 0)) {
        image_gen_error_set(err, "no_memory", "Out of memory building auth header");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    if (auth_header) {
        ESP_GOTO_ON_ERROR(esp_http_client_set_header(client, auth_header_name(req->auth_type, req->api_key_header_name),
                                                     auth_header),
                          cleanup, TAG, "Failed to set auth header");
    }
    for (size_t i = 0; i < req->extra_header_count; ++i) {
        if (req->extra_headers[i].name && req->extra_headers[i].value) {
            ESP_GOTO_ON_ERROR(esp_http_client_set_header(client, req->extra_headers[i].name,
                                                         req->extra_headers[i].value),
                              cleanup, TAG, "Failed to set extra header");
        }
    }

    ret = esp_http_client_open(client, (int)content_length);
    if (ret != ESP_OK) {
        image_gen_error_set(err, "transport_error", "HTTP connect failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }

    if (is_multipart) {
        ret = send_multipart_body(client, req, boundary, deadline_us, err);
    } else if (has_json_stream) {
        ret = write_all_http(client, req->json_prefix, strlen(req->json_prefix), deadline_us, req, err);
        if (ret == ESP_OK) {
            ret = write_file_base64_http(client, req->json_file_path, req->json_file_size, deadline_us, req, err);
        }
        if (ret == ESP_OK) {
            ret = write_all_http(client, req->json_suffix, strlen(req->json_suffix), deadline_us, req, err);
        }
    } else {
        ret = write_all_http(client, req->json_body, content_length, deadline_us, req, err);
    }
    if (ret != ESP_OK) {
        goto cleanup;
    }

    uint32_t rem = compute_remaining_ms(deadline_us, req->timeout_ms, req->remaining_ms,
                                        req->stop_requested, req->execution_ctx);
    if (!rem) {
        ret = set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                           "HTTP response deadline exceeded");
        goto cleanup;
    }
    esp_http_client_set_timeout_ms(client, (int)rem);

    int64_t hdr_len = esp_http_client_fetch_headers(client);
    if (hdr_len < 0) {
        image_gen_error_set(err, "transport_error", "Failed to read HTTP response headers");
        ret = ESP_FAIL;
        goto cleanup;
    }

    int status = esp_http_client_get_status_code(client);
    out_res->status_code = status;

    if (status < 200 || status >= 300) {
        ret = small_buf_init(&error_body, 512, IMAGE_GEN_HTTP_MAX_ERROR_BODY_BYTES);
        if (ret != ESP_OK) {
            image_gen_error_set(err, "no_memory", "Out of memory reading provider error");
            goto cleanup;
        }
        for (;;) {
            rem = compute_remaining_ms(deadline_us, req->timeout_ms, req->remaining_ms,
                                       req->stop_requested, req->execution_ctx);
            if (!rem) {
                ret = set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                                   "HTTP error body deadline exceeded");
                goto cleanup;
            }
            esp_http_client_set_timeout_ms(client, (int)rem);
            int n = esp_http_client_read(client, read_buf, IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
            if (n < 0) {
                break;
            }
            if (n == 0) {
                break;
            }
            /* Bound error response reading; keep diagnostic prefix even if server sends more. */
            if (error_body.len < error_body.limit - 1) {
                size_t keep = (size_t)n;
                if (keep > error_body.limit - 1 - error_body.len) {
                    keep = error_body.limit - 1 - error_body.len;
                }
                (void)small_buf_append(&error_body, read_buf, keep);
            }
        }
        set_http_provider_error(err, error_body.data, status);
        ret = ESP_FAIL;
        goto cleanup;
    }

    ret = small_buf_init(&stream.meta, 1024, IMAGE_GEN_HTTP_MAX_META_JSON_BYTES);
    if (ret != ESP_OK) {
        image_gen_error_set(err, "no_memory", "Out of memory allocating response metadata buffer");
        goto cleanup;
    }
    stream.target_key = req->stream_b64_key;
    stream.target_key_len = req->stream_b64_key ? strlen(req->stream_b64_key) : 0;
    stream.require_inline_data = req->stream_b64_require_inline_data;
    stream.temp_path = req->temp_output_path;
    stream.max_output_bytes = req->max_output_bytes;
    stream.on_progress = req->on_progress;
    stream.progress_ctx = req->execution_ctx;

    for (;;) {
        rem = compute_remaining_ms(deadline_us, req->timeout_ms, req->remaining_ms,
                                   req->stop_requested, req->execution_ctx);
        if (!rem) {
            ret = set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                               "HTTP response deadline exceeded");
            goto cleanup;
        }
        esp_http_client_set_timeout_ms(client, (int)rem);
        int n = esp_http_client_read(client, read_buf, IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
        if (n < 0) {
            image_gen_error_set(err, "transport_error", "HTTP response read failed");
            ret = ESP_FAIL;
            goto cleanup;
        }
        if (n == 0) {
            break;
        }
        b64_stream_feed(&stream, read_buf, (size_t)n);
        if (stream.error != ESP_OK) {
            image_gen_error_set(err, stream.error_code, "%s",
                                stream.error_message ? stream.error_message : "Stream decode failed");
            ret = stream.error;
            goto cleanup;
        }
    }

    ret = b64_stream_finish(&stream);
    if (ret != ESP_OK) {
        image_gen_error_set(err, stream.error_code, "%s",
                            stream.error_message ? stream.error_message : "Invalid image response");
        goto cleanup;
    }

    out_res->meta_json = stream.meta.data;
    stream.meta.data = NULL;
    out_res->wrote_b64_file = stream.b64_streamed;
    out_res->written_bytes = stream.written_bytes;
    ret = ESP_OK;

cleanup:
    if (ret != ESP_OK && !err->code) {
        image_gen_error_set(err, "transport_error", "HTTP request failed: %s", esp_err_to_name(ret));
    }
    b64_stream_cleanup(&stream);
    small_buf_free(&error_body);
    free(auth_header);
    free(read_buf);
    if (client) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
    }
    free(cfg);
    return ret;
}

void image_gen_http_post_result_clear(image_gen_http_post_result_t *res)
{
    if (!res) {
        return;
    }
    free(res->meta_json);
    memset(res, 0, sizeof(*res));
}

esp_err_t image_gen_http_get_json(const image_gen_http_get_json_t *req,
                                  char **out_json,
                                  int *out_status,
                                  image_gen_error_t *err)
{
    if (out_json) {
        *out_json = NULL;
    }
    if (out_status) {
        *out_status = 0;
    }
    if (!req || !req->url || !out_json || !err) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t initial_ms = req->remaining_ms ? req->remaining_ms(req->execution_ctx, req->timeout_ms) : req->timeout_ms;
    if (!initial_ms || (req->stop_requested && req->stop_requested(req->execution_ctx))) {
        return set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                            "HTTP poll deadline exceeded");
    }
    int64_t deadline_us = esp_timer_get_time() + (int64_t)initial_ms * 1000;

    esp_http_client_config_t *cfg = calloc(1, sizeof(*cfg));
    char *read_buf = malloc(IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
    char *auth_header = NULL;
    esp_http_client_handle_t client = NULL;
    small_buf_t body = {0};
    esp_err_t ret = ESP_OK;

    if (!cfg || !read_buf) {
        image_gen_error_set(err, "no_memory", "Out of memory allocating HTTP GET resources");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    cfg->url = req->url;
    cfg->timeout_ms = (int)initial_ms;
    cfg->disable_auto_redirect = true;
    cfg->buffer_size = IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
    cfg->keep_alive_enable = false;
    cfg->crt_bundle_attach = esp_crt_bundle_attach;

    client = esp_http_client_init(cfg);
    if (!client) {
        image_gen_error_set(err, "transport_error", "Failed to create HTTP GET client");
        ret = ESP_FAIL;
        goto cleanup;
    }

    ESP_GOTO_ON_ERROR(esp_http_client_set_method(client, HTTP_METHOD_GET),
                      cleanup, TAG, "Failed to set HTTP GET method");

    auth_header = build_auth_header(req->auth_type, req->api_key);
    if (!auth_header && req->api_key && req->api_key[0] &&
            (!req->auth_type || strcmp(req->auth_type, "none") != 0)) {
        image_gen_error_set(err, "no_memory", "Out of memory building auth header");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    if (auth_header) {
        ESP_GOTO_ON_ERROR(esp_http_client_set_header(client, auth_header_name(req->auth_type, req->api_key_header_name),
                                                     auth_header),
                          cleanup, TAG, "Failed to set auth header");
    }

    ret = esp_http_client_open(client, 0);
    if (ret != ESP_OK) {
        image_gen_error_set(err, "transport_error", "HTTP poll connect failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }

    uint32_t rem = compute_remaining_ms(deadline_us, req->timeout_ms, req->remaining_ms,
                                        req->stop_requested, req->execution_ctx);
    if (!rem) {
        ret = set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                           "HTTP poll deadline exceeded");
        goto cleanup;
    }
    esp_http_client_set_timeout_ms(client, (int)rem);

    int64_t hdr_len = esp_http_client_fetch_headers(client);
    if (hdr_len < 0) {
        image_gen_error_set(err, "transport_error", "Failed to read HTTP poll response headers");
        ret = ESP_FAIL;
        goto cleanup;
    }

    int status = esp_http_client_get_status_code(client);
    if (out_status) {
        *out_status = status;
    }

    size_t body_limit = (status >= 200 && status < 300) ? IMAGE_GEN_HTTP_MAX_META_JSON_BYTES :
                        IMAGE_GEN_HTTP_MAX_ERROR_BODY_BYTES;
    ret = small_buf_init(&body, 512, body_limit);
    if (ret != ESP_OK) {
        image_gen_error_set(err, "no_memory", "Out of memory reading HTTP poll response");
        goto cleanup;
    }

    for (;;) {
        rem = compute_remaining_ms(deadline_us, req->timeout_ms, req->remaining_ms,
                                   req->stop_requested, req->execution_ctx);
        if (!rem) {
            ret = set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                               "HTTP poll deadline exceeded");
            goto cleanup;
        }
        esp_http_client_set_timeout_ms(client, (int)rem);
        int n = esp_http_client_read(client, read_buf, IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
        if (n < 0) {
            image_gen_error_set(err, "transport_error", "HTTP poll response read failed");
            ret = ESP_FAIL;
            goto cleanup;
        }
        if (n == 0) {
            break;
        }
        if (status >= 200 && status < 300) {
            if (memchr(read_buf, '\0', (size_t)n) != NULL) {
                image_gen_error_set(err, "invalid_response", "Embedded NUL byte in provider response");
                ret = ESP_ERR_INVALID_RESPONSE;
                goto cleanup;
            }
            ret = small_buf_append(&body, read_buf, (size_t)n);
            if (ret != ESP_OK) {
                image_gen_error_set(err, ret == ESP_ERR_NO_MEM ? "no_memory" : "invalid_response",
                                    "HTTP poll response exceeds size limit");
                goto cleanup;
            }
        } else if (body.len < body.limit - 1) {
            size_t keep = (size_t)n;
            if (keep > body.limit - 1 - body.len) {
                keep = body.limit - 1 - body.len;
            }
            (void)small_buf_append(&body, read_buf, keep);
        }
    }

    if (status < 200 || status >= 300) {
        set_http_provider_error(err, body.data, status);
        ret = ESP_FAIL;
        goto cleanup;
    }

    *out_json = body.data;
    body.data = NULL;
    ret = ESP_OK;

cleanup:
    if (ret != ESP_OK && !err->code) {
        image_gen_error_set(err, "transport_error", "HTTP poll failed: %s", esp_err_to_name(ret));
    }
    small_buf_free(&body);
    free(auth_header);
    free(read_buf);
    if (client) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
    }
    free(cfg);
    return ret;
}

/* --- Public credential-free image URL downloader --- */

typedef struct {
    char location[IMAGE_GEN_HTTP_MAX_URL_BYTES];
    size_t header_bytes;
    bool header_overflow;
    bool location_overflow;
} download_hdr_state_t;

static esp_err_t download_header_event(esp_http_client_event_t *event)
{
    download_hdr_state_t *state = event ? event->user_data : NULL;
    if (!event || !state || event->event_id != HTTP_EVENT_ON_HEADER) {
        return ESP_OK;
    }
    size_t klen = event->header_key ? strlen(event->header_key) : 0;
    size_t vlen = event->header_value ? strlen(event->header_value) : 0;
    state->header_bytes += klen + vlen;
    if (state->header_bytes > IMAGE_GEN_HTTP_MAX_HEADER_BYTES) {
        state->header_overflow = true;
        return ESP_FAIL;
    }
    if (event->header_key && event->header_value && strcasecmp(event->header_key, "Location") == 0) {
        if (vlen >= sizeof(state->location)) {
            state->location_overflow = true;
            return ESP_FAIL;
        }
        memcpy(state->location, event->header_value, vlen + 1);
    }
    return ESP_OK;
}

static bool is_redirect_status(int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

esp_err_t image_gen_http_download(const image_gen_http_download_t *req,
                                  size_t *out_bytes,
                                  image_gen_error_t *err)
{
    if (out_bytes) {
        *out_bytes = 0;
    }
    if (!req || !req->url || !req->temp_output_path || !out_bytes || !err) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strncmp(req->url, "http://", 7) != 0 && strncmp(req->url, "https://", 8) != 0) {
        image_gen_error_set(err, "invalid_response", "Generated image URL must use HTTP or HTTPS");
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint32_t initial_ms = req->remaining_ms ? req->remaining_ms(req->execution_ctx, req->timeout_ms) : req->timeout_ms;
    if (!initial_ms || (req->stop_requested && req->stop_requested(req->execution_ctx))) {
        return set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                            "Image download deadline exceeded");
    }
    int64_t deadline_us = esp_timer_get_time() + (int64_t)initial_ms * 1000;

    char *current_url = strdup(req->url);
    char *read_buf = malloc(IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
    download_hdr_state_t *hdr_state = calloc(1, sizeof(*hdr_state));
    esp_http_client_config_t *cfg = calloc(1, sizeof(*cfg));
    FILE *file = NULL;
    esp_err_t ret = ESP_FAIL;

    if (!current_url || !read_buf || !hdr_state || !cfg) {
        image_gen_error_set(err, "no_memory", "Out of memory allocating download resources");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    for (unsigned hop = 0; hop <= IMAGE_GEN_MAX_REDIRECTS; ++hop) {
        uint32_t rem = compute_remaining_ms(deadline_us, req->timeout_ms, req->remaining_ms,
                                            req->stop_requested, req->execution_ctx);
        if (!rem) {
            ret = set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                               "Image download deadline exceeded");
            goto cleanup;
        }

        memset(hdr_state, 0, sizeof(*hdr_state));
        memset(cfg, 0, sizeof(*cfg));
        cfg->url = current_url;
        cfg->timeout_ms = (int)rem;
        cfg->disable_auto_redirect = true;
        cfg->buffer_size = IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
        cfg->keep_alive_enable = false;
        cfg->crt_bundle_attach = esp_crt_bundle_attach;
        cfg->event_handler = download_header_event;
        cfg->user_data = hdr_state;

        esp_http_client_handle_t client = esp_http_client_init(cfg);
        if (!client) {
            image_gen_error_set(err, "transport_error", "Failed to create download HTTP client");
            ret = ESP_FAIL;
            goto cleanup;
        }
        /* Intentionally send no Authorization or API-key headers to remote image URLs. */
        ret = esp_http_client_set_method(client, HTTP_METHOD_GET);
        if (ret != ESP_OK) {
            esp_http_client_cleanup(client);
            image_gen_error_set(err, "transport_error", "Failed to configure download HTTP method");
            goto cleanup;
        }

        ret = esp_http_client_open(client, 0);
        if (ret != ESP_OK) {
            esp_http_client_cleanup(client);
            image_gen_error_set(err, "transport_error", "Image download connect failed: %s", esp_err_to_name(ret));
            goto cleanup;
        }

        int64_t content_length = esp_http_client_fetch_headers(client);
        if (content_length < 0 || hdr_state->header_overflow || hdr_state->location_overflow) {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            image_gen_error_set(err, "invalid_response", "Failed to fetch image download headers");
            ret = ESP_FAIL;
            goto cleanup;
        }

        int status = esp_http_client_get_status_code(client);
        if (is_redirect_status(status) && hdr_state->location[0]) {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            if (hop == IMAGE_GEN_MAX_REDIRECTS) {
                image_gen_error_set(err, "invalid_response", "Too many redirects downloading generated image");
                ret = ESP_FAIL;
                goto cleanup;
            }
            bool was_https = strncmp(current_url, "https://", 8) == 0;
            bool next_https = strncmp(hdr_state->location, "https://", 8) == 0;
            bool next_http = strncmp(hdr_state->location, "http://", 7) == 0;
            if ((!next_https && !next_http) || (was_https && !next_https)) {
                image_gen_error_set(err, "invalid_response", "Refused unsafe redirect downloading generated image");
                ret = ESP_FAIL;
                goto cleanup;
            }
            char *next_url = strdup(hdr_state->location);
            if (!next_url) {
                image_gen_error_set(err, "no_memory", "Out of memory following download redirect");
                ret = ESP_ERR_NO_MEM;
                goto cleanup;
            }
            free(current_url);
            current_url = next_url;
            continue;
        }

        if (status < 200 || status >= 300) {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            image_gen_error_set(err, "provider_error", "Image download returned HTTP %d", status);
            ret = ESP_FAIL;
            goto cleanup;
        }
        if (content_length > 0 && (uint64_t)content_length > (uint64_t)req->max_output_bytes) {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            image_gen_error_set(err, "too_large", "Generated image exceeds max_bytes limit");
            ret = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }

        file = claw_utils_file_create_exclusive(req->temp_output_path);
        if (!file) {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            image_gen_error_set(err, "write_failed", "Failed to open temporary image output file");
            ret = ESP_FAIL;
            goto cleanup;
        }

        size_t total = 0;
        for (;;) {
            rem = compute_remaining_ms(deadline_us, req->timeout_ms, req->remaining_ms,
                                       req->stop_requested, req->execution_ctx);
            if (!rem) {
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                ret = set_deadline_or_cancel_error(err, req->stop_requested, req->execution_ctx,
                                                   "Image download deadline exceeded");
                goto cleanup;
            }
            esp_http_client_set_timeout_ms(client, (int)rem);
            int n = esp_http_client_read(client, read_buf, IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
            if (n < 0) {
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                image_gen_error_set(err, "transport_error", "Image download read failed");
                ret = ESP_FAIL;
                goto cleanup;
            }
            if (n == 0) {
                break;
            }
            if ((size_t)n > req->max_output_bytes - total) {
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                image_gen_error_set(err, "too_large", "Generated image exceeds max_bytes limit");
                ret = ESP_ERR_INVALID_SIZE;
                goto cleanup;
            }
            if (fwrite(read_buf, 1, (size_t)n, file) != (size_t)n) {
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                image_gen_error_set(err, "write_failed", "Failed to write downloaded image");
                ret = ESP_FAIL;
                goto cleanup;
            }
            total += (size_t)n;
            if (req->on_progress) {
                req->on_progress(req->execution_ctx, total);
            }
        }

        esp_http_client_close(client);
        esp_http_client_cleanup(client);

        int flush_rc = fflush(file);
        int sync_rc = (flush_rc == 0) ? fsync(fileno(file)) : -1;
        int close_rc = fclose(file);
        file = NULL;
        if (flush_rc != 0 || sync_rc != 0 || close_rc != 0) {
            image_gen_error_set(err, "write_failed", "Failed to flush downloaded image");
            ret = ESP_FAIL;
            goto cleanup;
        }
        if (total == 0 || (content_length > 0 && (uint64_t)total != (uint64_t)content_length)) {
            image_gen_error_set(err, "invalid_response", "Downloaded image is empty or truncated");
            ret = ESP_ERR_INVALID_RESPONSE;
            goto cleanup;
        }

        *out_bytes = total;
        ret = ESP_OK;
        break;
    }

cleanup:
    if (file) {
        fclose(file);
        file = NULL;
    }
    free(cfg);
    free(hdr_state);
    free(read_buf);
    free(current_url);
    return ret;
}
