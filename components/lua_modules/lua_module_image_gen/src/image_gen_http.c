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
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"

#define IMAGE_GEN_HTTP_IO_CHUNK_BYTES        4096U
#define IMAGE_GEN_HTTP_MAX_META_JSON_BYTES   (64U * 1024U)
#define IMAGE_GEN_HTTP_MAX_ERROR_BODY_BYTES  (16U * 1024U)
#define IMAGE_GEN_HTTP_MAX_HEADER_BYTES      8192U
#define IMAGE_GEN_HTTP_MAX_URL_BYTES         4096U
#define IMAGE_GEN_B64_DECODE_IN_BYTES        1024U
#define IMAGE_GEN_B64_DECODE_OUT_BYTES       768U
#define IMAGE_GEN_B64_ENCODE_IN_BYTES        3072U /* Multiple of 3 avoids intermediate '=' padding */
#define IMAGE_GEN_B64_ENCODE_OUT_BYTES       4097U

/* --- Shared deadline, auth, and HTTP client helpers --- */

typedef struct {
    uint32_t max_ms;
    int64_t deadline_us;
    uint32_t (*remaining_ms)(void *ctx, uint32_t maximum);
    bool (*stop_requested)(void *ctx);
    void *ctx;
} http_budget_t;

typedef struct {
    const char *url;
    esp_http_client_method_t method;
    const char *auth_type;
    const char *api_key;
    const char *api_key_header_name;
    const char *content_type;
    const image_gen_http_header_t *extra_headers;
    size_t extra_header_count;
    http_event_handle_cb event_handler;
    void *user_data;
    int write_len;
    bool tx_buffer;
} http_open_opts_t;

static esp_err_t http_budget_fail(const http_budget_t *b, image_gen_error_t *err)
{
    if (b->stop_requested && b->stop_requested(b->ctx)) {
        image_gen_error_set(err, "cancelled", "cancelled");
        return ESP_ERR_INVALID_STATE;
    }
    image_gen_error_set(err, "timeout", "deadline exceeded");
    return ESP_ERR_TIMEOUT;
}

static esp_err_t http_budget_init(http_budget_t *b,
                                  uint32_t timeout_ms,
                                  uint32_t (*remaining_ms)(void *ctx, uint32_t maximum),
                                  bool (*stop_requested)(void *ctx),
                                  void *ctx,
                                  uint32_t *out_initial_ms,
                                  image_gen_error_t *err)
{
    b->max_ms = timeout_ms;
    b->remaining_ms = remaining_ms;
    b->stop_requested = stop_requested;
    b->ctx = ctx;
    uint32_t initial_ms = remaining_ms ? remaining_ms(ctx, timeout_ms) : timeout_ms;
    if (!initial_ms || (stop_requested && stop_requested(ctx))) {
        return http_budget_fail(b, err);
    }
    b->deadline_us = esp_timer_get_time() + (int64_t)initial_ms * 1000;
    *out_initial_ms = initial_ms;
    return ESP_OK;
}

static uint32_t http_budget_left(const http_budget_t *b, image_gen_error_t *err)
{
    uint32_t rem = image_gen_remaining_ms(b->deadline_us, b->max_ms, b->remaining_ms, b->stop_requested, b->ctx);
    if (!rem) {
        (void)http_budget_fail(b, err);
    }
    return rem;
}

static void http_close_client(esp_http_client_handle_t *client)
{
    if (client && *client) {
        esp_http_client_close(*client);
        esp_http_client_cleanup(*client);
        *client = NULL;
    }
}

static esp_err_t file_sync_close(FILE **file, image_gen_error_t *err)
{
    if (!file || !*file) {
        return ESP_OK;
    }
    FILE *f = *file;
    *file = NULL;
    int flush_rc = fflush(f);
    int sync_rc = (flush_rc == 0) ? fsync(fileno(f)) : -1;
    int close_rc = fclose(f);
    if (flush_rc != 0 || sync_rc != 0 || close_rc != 0) {
        image_gen_error_set(err, "write_failed", "file flush failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t http_client_open_req(const http_open_opts_t *opts,
                                      uint32_t timeout_ms,
                                      esp_http_client_handle_t *out_client,
                                      image_gen_error_t *err)
{
    *out_client = NULL;
    esp_http_client_config_t *cfg = calloc(1, sizeof(*cfg));
    if (!cfg) {
        return image_gen_set_oom(err);
    }
    cfg->url = opts->url;
    cfg->timeout_ms = (int)timeout_ms;
    cfg->disable_auto_redirect = true;
    cfg->buffer_size = IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
    if (opts->tx_buffer) {
        cfg->buffer_size_tx = IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
    }
    cfg->keep_alive_enable = false;
    cfg->crt_bundle_attach = esp_crt_bundle_attach;
    cfg->event_handler = opts->event_handler;
    cfg->user_data = opts->user_data;

    esp_http_client_handle_t client = esp_http_client_init(cfg);
    free(cfg);
    if (!client) {
        image_gen_error_set(err, "transport_error", "HTTP init failed");
        return ESP_FAIL;
    }

    char *auth_val = NULL;
    esp_err_t ret = esp_http_client_set_method(client, opts->method);
    if (ret == ESP_OK && opts->content_type) {
        ret = esp_http_client_set_header(client, "Content-Type", opts->content_type);
    }
    if (ret == ESP_OK && opts->api_key && opts->api_key[0]) {
        const char *kind = (opts->auth_type && opts->auth_type[0]) ? opts->auth_type : "bearer";
        if (strcmp(kind, "none") != 0) {
            bool is_api_key = (strcmp(kind, "api-key") == 0);
            auth_val = is_api_key ? strdup(opts->api_key) : image_gen_format("Bearer %s", opts->api_key);
            if (!auth_val) {
                ret = image_gen_set_oom(err);
            } else {
                const char *hdr = is_api_key
                                  ? ((opts->api_key_header_name && opts->api_key_header_name[0])
                                     ? opts->api_key_header_name : "X-API-Key")
                                  : "Authorization";
                ret = esp_http_client_set_header(client, hdr, auth_val);
            }
        }
    }
    for (size_t i = 0; ret == ESP_OK && i < opts->extra_header_count; ++i) {
        if (opts->extra_headers[i].name && opts->extra_headers[i].value) {
            ret = esp_http_client_set_header(client, opts->extra_headers[i].name, opts->extra_headers[i].value);
        }
    }
    free(auth_val);
    if (ret == ESP_OK) {
        ret = esp_http_client_open(client, opts->write_len);
    }
    if (ret != ESP_OK) {
        esp_http_client_cleanup(client);
        image_gen_error_set(err, "transport_error", "HTTP connect failed: %s", esp_err_to_name(ret));
        return ret;
    }
    *out_client = client;
    return ESP_OK;
}

static esp_err_t http_read_chunk(esp_http_client_handle_t client,
                                 char *read_buf,
                                 const http_budget_t *budget,
                                 int *out_len,
                                 image_gen_error_t *err)
{
    uint32_t rem = http_budget_left(budget, err);
    if (!rem) {
        return (budget->stop_requested && budget->stop_requested(budget->ctx))
               ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
    }
    esp_http_client_set_timeout_ms(client, (int)rem);
    int n = esp_http_client_read(client, read_buf, IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
    if (n < 0) {
        image_gen_error_set(err, "transport_error", "HTTP read failed");
        return ESP_FAIL;
    }
    *out_len = n;
    return ESP_OK;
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

static esp_err_t http_read_error_body(esp_http_client_handle_t client,
                                      char *read_buf,
                                      const http_budget_t *budget,
                                      int status,
                                      image_gen_error_t *err)
{
    small_buf_t body = {0};
    if (small_buf_init(&body, 512, IMAGE_GEN_HTTP_MAX_ERROR_BODY_BYTES) != ESP_OK) {
        return image_gen_set_oom(err);
    }
    for (;;) {
        uint32_t rem = http_budget_left(budget, err);
        if (!rem) {
            small_buf_free(&body);
            return (budget->stop_requested && budget->stop_requested(budget->ctx))
                   ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
        }
        esp_http_client_set_timeout_ms(client, (int)rem);
        int n = esp_http_client_read(client, read_buf, IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
        if (n <= 0) {
            break;
        }
        if (body.len < body.limit - 1) {
            size_t keep = (size_t)n;
            if (keep > body.limit - 1 - body.len) {
                keep = body.limit - 1 - body.len;
            }
            (void)small_buf_append(&body, read_buf, keep);
        }
    }
    set_http_provider_error(err, body.data, status);
    small_buf_free(&body);
    return ESP_FAIL;
}

/* --- Streaming JSON + base64 decoder --- */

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
    bool b64_skip;
    bool b64_pad_seen;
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
    const char *error_message;
} b64_json_stream_t;

static void b64_stream_fail(b64_json_stream_t *s, esp_err_t err, const char *code, const char *msg)
{
    if (s->error == ESP_OK) {
        s->error = err;
        s->error_code = code;
        s->error_message = msg;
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
        b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "invalid base64 length");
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
    if (mbedtls_base64_decode(decoded, sizeof(decoded), &out_len, s->b64_buf, to_decode) != 0) {
        b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "base64 decode failed");
        return;
    }
    if (out_len > s->max_output_bytes - s->written_bytes) {
        b64_stream_fail(s, ESP_ERR_INVALID_SIZE, "too_large", "image exceeds max_bytes");
        return;
    }
    if (out_len > 0) {
        if (!s->file) {
            s->file = claw_utils_file_create_exclusive(s->temp_path);
            if (!s->file) {
                b64_stream_fail(s, ESP_FAIL, "write_failed", "open temp file failed");
                return;
            }
        }
        if (fwrite(decoded, 1, out_len, s->file) != out_len) {
            b64_stream_fail(s, ESP_FAIL, "write_failed", "write image failed");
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
    if (s->b64_skip || s->error != ESP_OK || ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
        return;
    }
    if (ch == '=') {
        s->b64_pad_seen = true;
    } else if (s->b64_pad_seen) {
        b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "invalid base64 padding");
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
                        err == ESP_ERR_NO_MEM ? "out of memory" : "metadata exceeds limit");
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

static void track_inline_brace(b64_json_stream_t *s, char c)
{
    if (s->inline_depth > 0) {
        if (c == '{') {
            s->inline_depth++;
        } else if (c == '}') {
            s->inline_depth--;
        }
    }
}

static void b64_stream_feed(b64_json_stream_t *s, const char *data, size_t len)
{
    for (size_t i = 0; i < len && s->error == ESP_OK; ++i) {
        char c = data[i];
        if (c == '\0') {
            b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "embedded NUL byte");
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
            } else {
                track_inline_brace(s, c);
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
                    track_inline_brace(s, c);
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
                /* Replace base64 string contents with "" in meta while streaming to file. */
                s->b64_skip = s->b64_seen;
                s->b64_seen = true;
                s->b64_streamed = true;
                s->b64_pad_seen = false;
                s->b64_len = 0;
                s->state = JSON_SCAN_B64_VALUE;
            } else if (!is_json_ws(c)) {
                track_inline_brace(s, c);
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
            } else if (c != 'n' && c != 'r' && c != 't') {
                b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "invalid base64 escape");
            }
            s->state = JSON_SCAN_B64_VALUE;
            break;
        }
    }
}

static esp_err_t b64_stream_finish(b64_json_stream_t *s, image_gen_error_t *err)
{
    if (s->file) {
        esp_err_t flush_err = file_sync_close(&s->file, err);
        if (s->error == ESP_OK && flush_err != ESP_OK) {
            return flush_err;
        }
    }
    if (s->error == ESP_OK && s->b64_streamed && (!s->b64_closed || s->written_bytes == 0)) {
        b64_stream_fail(s, ESP_ERR_INVALID_RESPONSE, "invalid_response", "empty or truncated base64");
    }
    if (s->error != ESP_OK) {
        image_gen_error_set(err, s->error_code, "%s", s->error_message ? s->error_message : "stream decode failed");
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
}

/* --- Streaming write helpers --- */

static esp_err_t write_all_http(esp_http_client_handle_t client,
                                const char *data,
                                size_t len,
                                const http_budget_t *budget,
                                image_gen_error_t *err)
{
    size_t sent = 0;
    while (sent < len) {
        uint32_t rem = http_budget_left(budget, err);
        if (!rem) {
            return (budget->stop_requested && budget->stop_requested(budget->ctx))
                   ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
        }
        esp_http_client_set_timeout_ms(client, (int)rem);
        size_t chunk = len - sent;
        if (chunk > IMAGE_GEN_HTTP_IO_CHUNK_BYTES) {
            chunk = IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
        }
        int written = esp_http_client_write(client, data + sent, (int)chunk);
        if (written <= 0) {
            image_gen_error_set(err, "transport_error", "HTTP write failed");
            return ESP_FAIL;
        }
        sent += (size_t)written;
    }
    return ESP_OK;
}

static esp_err_t write_file_stream_http(esp_http_client_handle_t client,
                                        const char *path,
                                        size_t expected_size,
                                        bool encode_b64,
                                        const http_budget_t *budget,
                                        image_gen_error_t *err)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        image_gen_error_set(err, "not_found", "open input file failed");
        return ESP_ERR_NOT_FOUND;
    }
    size_t raw_cap = encode_b64 ? IMAGE_GEN_B64_ENCODE_IN_BYTES : IMAGE_GEN_HTTP_IO_CHUNK_BYTES;
    uint8_t *raw_buf = malloc(raw_cap);
    unsigned char *b64_buf = encode_b64 ? malloc(IMAGE_GEN_B64_ENCODE_OUT_BYTES) : NULL;
    if (!raw_buf || (encode_b64 && !b64_buf)) {
        free(b64_buf);
        free(raw_buf);
        fclose(file);
        return image_gen_set_oom(err);
    }
    size_t total = 0;
    esp_err_t ret = ESP_OK;
    while (total < expected_size) {
        size_t want = expected_size - total;
        if (want > raw_cap) {
            want = raw_cap;
        }
        size_t got = fread(raw_buf, 1, want, file);
        if (got == 0) {
            image_gen_error_set(err, "write_failed", "input file truncated");
            ret = ESP_FAIL;
            break;
        }
        const char *out_ptr = (const char *)raw_buf;
        size_t out_len = got;
        if (encode_b64) {
            if (mbedtls_base64_encode(b64_buf, IMAGE_GEN_B64_ENCODE_OUT_BYTES, &out_len, raw_buf, got) != 0) {
                image_gen_error_set(err, "write_failed", "base64 encode failed");
                ret = ESP_FAIL;
                break;
            }
            out_ptr = (const char *)b64_buf;
        }
        ret = write_all_http(client, out_ptr, out_len, budget, err);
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
    if (tail > SIZE_MAX - total || total + tail > (size_t)INT_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    *out_len = total + tail;
    return ESP_OK;
}

static esp_err_t send_multipart_body(esp_http_client_handle_t client,
                                     const image_gen_http_post_t *req,
                                     const char *boundary,
                                     const http_budget_t *budget,
                                     image_gen_error_t *err)
{
    char header_buf[384];
    for (size_t i = 0; i < req->field_count; ++i) {
        size_t hdr_len = format_field_header(header_buf, sizeof(header_buf), boundary, req->fields[i].name);
        if (hdr_len == 0 || hdr_len >= sizeof(header_buf)) {
            image_gen_error_set(err, "invalid_args", "multipart header overflow");
            return ESP_ERR_INVALID_SIZE;
        }
        esp_err_t ret = write_all_http(client, header_buf, hdr_len, budget, err);
        if (ret == ESP_OK) {
            ret = write_all_http(client, req->fields[i].value, strlen(req->fields[i].value), budget, err);
        }
        if (ret == ESP_OK) {
            ret = write_all_http(client, "\r\n", 2, budget, err);
        }
        if (ret != ESP_OK) {
            return ret;
        }
    }
    for (size_t i = 0; i < req->file_count; ++i) {
        size_t hdr_len = format_file_header(header_buf, sizeof(header_buf), boundary, &req->files[i]);
        if (hdr_len == 0 || hdr_len >= sizeof(header_buf)) {
            image_gen_error_set(err, "invalid_args", "multipart header overflow");
            return ESP_ERR_INVALID_SIZE;
        }
        esp_err_t ret = write_all_http(client, header_buf, hdr_len, budget, err);
        if (ret == ESP_OK) {
            ret = write_file_stream_http(client, req->files[i].file_path, req->files[i].file_size, false, budget, err);
        }
        if (ret == ESP_OK) {
            ret = write_all_http(client, "\r\n", 2, budget, err);
        }
        if (ret != ESP_OK) {
            return ret;
        }
    }
    int tail_len = snprintf(header_buf, sizeof(header_buf), "--%s--\r\n", boundary);
    if (tail_len <= 0 || (size_t)tail_len >= sizeof(header_buf)) {
        return ESP_FAIL;
    }
    return write_all_http(client, header_buf, (size_t)tail_len, budget, err);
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

    http_budget_t budget = {0};
    uint32_t initial_ms = 0;
    esp_err_t ret = http_budget_init(&budget, req->timeout_ms, req->remaining_ms,
                                     req->stop_requested, req->execution_ctx, &initial_ms, err);
    if (ret != ESP_OK) {
        return ret;
    }

    char boundary[48] = {0};
    char content_type[96] = "application/json";
    size_t content_length = 0;

    if (is_multipart) {
        snprintf(boundary, sizeof(boundary), "----ClawImgGen%08x%08x",
                 (unsigned)esp_random(), (unsigned)esp_random());
        snprintf(content_type, sizeof(content_type), "multipart/form-data; boundary=%s", boundary);
        ret = calc_multipart_length(req, boundary, &content_length);
    } else if (has_json_stream) {
        size_t prefix_len = strlen(req->json_prefix);
        size_t suffix_len = strlen(req->json_suffix);
        if (req->json_file_size > (SIZE_MAX - 2U) / 4U * 3U) {
            ret = ESP_ERR_INVALID_SIZE;
        } else {
            size_t b64_len = ((req->json_file_size + 2U) / 3U) * 4U;
            if (prefix_len > SIZE_MAX - b64_len || suffix_len > SIZE_MAX - prefix_len - b64_len ||
                    prefix_len + b64_len + suffix_len > (size_t)INT_MAX) {
                ret = ESP_ERR_INVALID_SIZE;
            } else {
                content_length = prefix_len + b64_len + suffix_len;
            }
        }
    } else {
        content_length = strlen(req->json_body);
        if (content_length > (size_t)INT_MAX) {
            ret = ESP_ERR_INVALID_SIZE;
        }
    }
    if (ret != ESP_OK) {
        image_gen_error_set(err, "too_large", "request exceeds size limit");
        return ret;
    }

    char *read_buf = malloc(IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
    esp_http_client_handle_t client = NULL;
    b64_json_stream_t stream = {0};
    if (!read_buf) {
        return image_gen_set_oom(err);
    }

    const http_open_opts_t open_opts = {
        .url = req->url,
        .method = HTTP_METHOD_POST,
        .auth_type = req->auth_type,
        .api_key = req->api_key,
        .api_key_header_name = req->api_key_header_name,
        .content_type = content_type,
        .extra_headers = req->extra_headers,
        .extra_header_count = req->extra_header_count,
        .write_len = (int)content_length,
        .tx_buffer = true,
    };
    ret = http_client_open_req(&open_opts, initial_ms, &client, err);
    if (ret != ESP_OK) {
        goto cleanup;
    }

    if (is_multipart) {
        ret = send_multipart_body(client, req, boundary, &budget, err);
    } else if (has_json_stream) {
        ret = write_all_http(client, req->json_prefix, strlen(req->json_prefix), &budget, err);
        if (ret == ESP_OK) {
            ret = write_file_stream_http(client, req->json_file_path, req->json_file_size, true, &budget, err);
        }
        if (ret == ESP_OK) {
            ret = write_all_http(client, req->json_suffix, strlen(req->json_suffix), &budget, err);
        }
    } else {
        ret = write_all_http(client, req->json_body, content_length, &budget, err);
    }
    if (ret != ESP_OK) {
        goto cleanup;
    }

    uint32_t rem = http_budget_left(&budget, err);
    if (!rem) {
        ret = (budget.stop_requested && budget.stop_requested(budget.ctx)) ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
        goto cleanup;
    }
    esp_http_client_set_timeout_ms(client, (int)rem);
    if (esp_http_client_fetch_headers(client) < 0) {
        image_gen_error_set(err, "transport_error", "HTTP fetch headers failed");
        ret = ESP_FAIL;
        goto cleanup;
    }

    int status = esp_http_client_get_status_code(client);
    out_res->status_code = status;
    if (status < 200 || status >= 300) {
        ret = http_read_error_body(client, read_buf, &budget, status, err);
        goto cleanup;
    }

    if (small_buf_init(&stream.meta, 1024, IMAGE_GEN_HTTP_MAX_META_JSON_BYTES) != ESP_OK) {
        ret = image_gen_set_oom(err);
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
        int n = 0;
        ret = http_read_chunk(client, read_buf, &budget, &n, err);
        if (ret != ESP_OK || n == 0) {
            break;
        }
        b64_stream_feed(&stream, read_buf, (size_t)n);
        if (stream.error != ESP_OK) {
            ret = b64_stream_finish(&stream, err);
            goto cleanup;
        }
    }
    if (ret != ESP_OK) {
        goto cleanup;
    }

    ret = b64_stream_finish(&stream, err);
    if (ret == ESP_OK) {
        out_res->meta_json = stream.meta.data;
        stream.meta.data = NULL;
        out_res->wrote_b64_file = stream.b64_streamed;
        out_res->written_bytes = stream.written_bytes;
    }

cleanup:
    b64_stream_cleanup(&stream);
    free(read_buf);
    http_close_client(&client);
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

    http_budget_t budget = {0};
    uint32_t initial_ms = 0;
    esp_err_t ret = http_budget_init(&budget, req->timeout_ms, req->remaining_ms,
                                     req->stop_requested, req->execution_ctx, &initial_ms, err);
    if (ret != ESP_OK) {
        return ret;
    }

    char *read_buf = malloc(IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
    esp_http_client_handle_t client = NULL;
    small_buf_t body = {0};
    if (!read_buf) {
        return image_gen_set_oom(err);
    }

    const http_open_opts_t open_opts = {
        .url = req->url,
        .method = HTTP_METHOD_GET,
        .auth_type = req->auth_type,
        .api_key = req->api_key,
        .api_key_header_name = req->api_key_header_name,
    };
    ret = http_client_open_req(&open_opts, initial_ms, &client, err);
    if (ret != ESP_OK) {
        goto cleanup;
    }

    uint32_t rem = http_budget_left(&budget, err);
    if (!rem) {
        ret = (budget.stop_requested && budget.stop_requested(budget.ctx)) ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
        goto cleanup;
    }
    esp_http_client_set_timeout_ms(client, (int)rem);
    if (esp_http_client_fetch_headers(client) < 0) {
        image_gen_error_set(err, "transport_error", "HTTP fetch headers failed");
        ret = ESP_FAIL;
        goto cleanup;
    }

    int status = esp_http_client_get_status_code(client);
    if (out_status) {
        *out_status = status;
    }
    if (status < 200 || status >= 300) {
        ret = http_read_error_body(client, read_buf, &budget, status, err);
        goto cleanup;
    }

    if (small_buf_init(&body, 512, IMAGE_GEN_HTTP_MAX_META_JSON_BYTES) != ESP_OK) {
        ret = image_gen_set_oom(err);
        goto cleanup;
    }
    for (;;) {
        int n = 0;
        ret = http_read_chunk(client, read_buf, &budget, &n, err);
        if (ret != ESP_OK || n == 0) {
            break;
        }
        if (memchr(read_buf, '\0', (size_t)n) != NULL) {
            image_gen_error_set(err, "invalid_response", "embedded NUL byte");
            ret = ESP_ERR_INVALID_RESPONSE;
            goto cleanup;
        }
        ret = small_buf_append(&body, read_buf, (size_t)n);
        if (ret != ESP_OK) {
            if (ret == ESP_ERR_NO_MEM) {
                (void)image_gen_set_oom(err);
            } else {
                image_gen_error_set(err, "invalid_response", "response exceeds limit");
            }
            goto cleanup;
        }
    }
    if (ret == ESP_OK) {
        *out_json = body.data;
        body.data = NULL;
    }

cleanup:
    small_buf_free(&body);
    free(read_buf);
    http_close_client(&client);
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
        image_gen_error_set(err, "invalid_response", "invalid image URL scheme");
        return ESP_ERR_INVALID_RESPONSE;
    }

    http_budget_t budget = {0};
    uint32_t initial_ms = 0;
    esp_err_t ret = http_budget_init(&budget, req->timeout_ms, req->remaining_ms,
                                     req->stop_requested, req->execution_ctx, &initial_ms, err);
    if (ret != ESP_OK) {
        return ret;
    }

    char *current_url = strdup(req->url);
    char *read_buf = malloc(IMAGE_GEN_HTTP_IO_CHUNK_BYTES);
    download_hdr_state_t *hdr_state = calloc(1, sizeof(*hdr_state));
    esp_http_client_handle_t client = NULL;
    FILE *file = NULL;
    ret = ESP_FAIL;

    if (!current_url || !read_buf || !hdr_state) {
        ret = image_gen_set_oom(err);
        goto cleanup;
    }

    for (unsigned hop = 0; hop <= IMAGE_GEN_MAX_REDIRECTS; ++hop) {
        uint32_t rem = http_budget_left(&budget, err);
        if (!rem) {
            ret = (budget.stop_requested && budget.stop_requested(budget.ctx)) ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
            goto cleanup;
        }
        memset(hdr_state, 0, sizeof(*hdr_state));

        /* Intentionally send no Authorization or API-key headers to remote image URLs. */
        const http_open_opts_t open_opts = {
            .url = current_url,
            .method = HTTP_METHOD_GET,
            .event_handler = download_header_event,
            .user_data = hdr_state,
        };
        ret = http_client_open_req(&open_opts, rem, &client, err);
        if (ret != ESP_OK) {
            goto cleanup;
        }

        int64_t content_length = esp_http_client_fetch_headers(client);
        if (content_length < 0 || hdr_state->header_overflow || hdr_state->location_overflow) {
            image_gen_error_set(err, "invalid_response", "download headers failed");
            ret = ESP_FAIL;
            goto cleanup;
        }

        int status = esp_http_client_get_status_code(client);
        if (is_redirect_status(status) && hdr_state->location[0]) {
            http_close_client(&client);
            if (hop == IMAGE_GEN_MAX_REDIRECTS) {
                image_gen_error_set(err, "invalid_response", "too many redirects");
                ret = ESP_FAIL;
                goto cleanup;
            }
            bool was_https = strncmp(current_url, "https://", 8) == 0;
            bool next_https = strncmp(hdr_state->location, "https://", 8) == 0;
            bool next_http = strncmp(hdr_state->location, "http://", 7) == 0;
            if ((!next_https && !next_http) || (was_https && !next_https)) {
                image_gen_error_set(err, "invalid_response", "unsafe redirect");
                ret = ESP_FAIL;
                goto cleanup;
            }
            char *next_url = strdup(hdr_state->location);
            if (!next_url) {
                ret = image_gen_set_oom(err);
                goto cleanup;
            }
            free(current_url);
            current_url = next_url;
            continue;
        }

        if (status < 200 || status >= 300) {
            image_gen_error_set(err, "provider_error", "download HTTP %d", status);
            ret = ESP_FAIL;
            goto cleanup;
        }
        if (content_length > 0 && (uint64_t)content_length > (uint64_t)req->max_output_bytes) {
            image_gen_error_set(err, "too_large", "image exceeds max_bytes");
            ret = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }

        file = claw_utils_file_create_exclusive(req->temp_output_path);
        if (!file) {
            image_gen_error_set(err, "write_failed", "open temp file failed");
            ret = ESP_FAIL;
            goto cleanup;
        }

        size_t total = 0;
        for (;;) {
            int n = 0;
            ret = http_read_chunk(client, read_buf, &budget, &n, err);
            if (ret != ESP_OK || n == 0) {
                break;
            }
            if ((size_t)n > req->max_output_bytes - total) {
                image_gen_error_set(err, "too_large", "image exceeds max_bytes");
                ret = ESP_ERR_INVALID_SIZE;
                goto cleanup;
            }
            if (fwrite(read_buf, 1, (size_t)n, file) != (size_t)n) {
                image_gen_error_set(err, "write_failed", "write image failed");
                ret = ESP_FAIL;
                goto cleanup;
            }
            total += (size_t)n;
            if (req->on_progress) {
                req->on_progress(req->execution_ctx, total);
            }
        }
        if (ret != ESP_OK) {
            goto cleanup;
        }

        http_close_client(&client);
        ret = file_sync_close(&file, err);
        if (ret != ESP_OK) {
            goto cleanup;
        }
        if (total == 0 || (content_length > 0 && (uint64_t)total != (uint64_t)content_length)) {
            image_gen_error_set(err, "invalid_response", "download empty or truncated");
            ret = ESP_ERR_INVALID_RESPONSE;
            goto cleanup;
        }

        *out_bytes = total;
        ret = ESP_OK;
        break;
    }

cleanup:
    http_close_client(&client);
    if (file) {
        fclose(file);
        file = NULL;
    }
    free(hdr_state);
    free(read_buf);
    free(current_url);
    return ret;
}
