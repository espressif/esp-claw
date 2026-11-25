/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_http.h"
#include "im_http.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int budget = -1;
static bool allocation_failed;
static size_t largest;
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t s);
void *__real_realloc(void *p, size_t n);
static bool allocation(size_t n)
{
    if (n > largest) {
        largest = n;
    }
    if (budget < 0) {
        return true;
    }
    if (budget--) {
        return true;
    }
    allocation_failed = true;
    return false;
}

void *__wrap_malloc(size_t n)
{
    return allocation(n) ? __real_malloc(n) : NULL;
}

void *__wrap_calloc(size_t n, size_t s)
{
    return allocation(n * s) ? __real_calloc(n, s) : NULL;
}

void *__wrap_realloc(void *p, size_t n)
{
    return allocation(n) ? __real_realloc(p, n) : NULL;
}

static int64_t now = 1000000;
int64_t esp_timer_get_time(void)
{
    return now;
}

const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "host-error";
}

static bool cancelled;
static bool stop(void *ctx)
{
    (void)ctx;
    return cancelled;
}

static const claw_im_gateway_control_t control = {.stop_requested = stop};
enum {
    GOOD,
    EMPTY,
    STATUS_ERROR,
    INCOMPLETE,
    DUP_PARAM,
    BIG_HEADER,
    BAD_PARAM,
    MISSING_HEADER,
    BAD_DATA,
    CANCEL_DATA,
    EXPIRE_DATA,
    INIT_FAIL,
    HEADER_FAIL,
    OPEN_FAIL,
    WRITE_FAIL,
    READ_FAIL,
    FETCH_FAIL,
    PREFETCH,
    TRAILERS,
    TIMEOUT_FAIL,
    WRITE_OVERFLOW
};
static int mode, calls, active, closes, expected_timeout;
static bool json_reply;
static size_t response_size = 200003, request_size = 200003;
struct host_http_t {
    esp_http_client_config_t config;
    size_t written, received;
    int expected;
    bool closed, complete, cached;
    unsigned char data[2048];
};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c)
{
    assert(c->disable_auto_redirect && c->crt_bundle_attach && c->buffer_size == 2048 && c->timeout_ms > 0);
    if (expected_timeout) {
        assert(c->timeout_ms == expected_timeout);
    }
    if (mode == INIT_FAIL) {
        return NULL;
    }
    esp_http_client_handle_t h = __real_calloc(1, sizeof(*h));
    assert(h);
    h->config = *c;
    active++;
    return h;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t h)
{
    free(h);
    active--;
    return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t h)
{
    if (!h->closed) {
        h->closed = true;
        closes++;
        esp_http_client_event_t e = {
            .client = h, .user_data = h->config.user_data, .event_id = HTTP_EVENT_DISCONNECTED
        };
        assert(h->config.event_handler(&e) == ESP_OK);
    }
    return ESP_OK;
}

esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t h, int timeout)
{
    assert(timeout > 0 && timeout <= h->config.timeout_ms);
    return mode == TIMEOUT_FAIL ? ESP_FAIL : ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t h, const char *key, const char *value)
{
    (void)h;
    assert(key && value);
    return mode == HEADER_FAIL ? ESP_FAIL : ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t h, int length)
{
    assert(!h->closed && (size_t)length == request_size);
    h->expected = length;
    calls++;
    return mode == OPEN_FAIL ? ESP_FAIL : ESP_OK;
}

esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t h, const char *data, int size)
{
    (void)h;
    (void)data;
    (void)size;
    abort();
}

int esp_http_client_write(esp_http_client_handle_t h, const char *data, int n)
{
    assert(n > 0 && n <= 2048 && !h->closed);
    if (mode == WRITE_FAIL) {
        return -1;
    }
    if (mode == WRITE_OVERFLOW) {
        return n + 1;
    }
    if (n > 17) {
        n = 17;    // Production must handle partial writes without replaying bytes.
    }
    for (int i = 0; i < n; i++) {
        assert((unsigned char)data[i] == (h->written + i) % 251);
    }
    h->written += n;
    assert(h->written <= (size_t)h->expected);
    return n;
}

static void header(esp_http_client_handle_t h, const char *key, const char *value)
{
    esp_http_client_event_t e = {.client = h,
                                 .user_data = h->config.user_data,
                                 .event_id = HTTP_EVENT_ON_HEADER,
                                 .header_key = key,
                                 .header_value = value
                                };
    (void)h->config.event_handler(&e); // Real SDK ignores the callback's return code.
}

static int data(esp_http_client_handle_t h, size_t n)
{
    if (n > sizeof(h->data)) {
        n = sizeof(h->data);
    }
    for (size_t i = 0; i < n; i++) {
        h->data[i] = json_reply ? (unsigned char)"{}"[h->received + i] : (h->received + i) % 251;
    }
    esp_http_client_event_t e = {.client = h,
                                 .user_data = h->config.user_data,
                                 .event_id = HTTP_EVENT_ON_DATA,
                                 .data = h->data,
                                 .data_len = (int)n
                                };
    if (mode == BAD_DATA) {
        e.data = NULL;
        e.data_len = -1;
    }
    if (mode == CANCEL_DATA) {
        cancelled = true;
    }
    if (mode == EXPIRE_DATA) {
        now += 61000000;
    }
    (void)h->config.event_handler(&e);
    h->received += n;
    if (h->received == response_size && mode != INCOMPLETE && mode != TRAILERS) {
        h->complete = true;
    }
    return n;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h)
{
    assert(h->written == (size_t)h->expected);
    if (mode == FETCH_FAIL) {
        return -1;
    }
    header(h, "x-encrypted-param", "safe+query/param==");
    if (mode == DUP_PARAM) {
        header(h, "X-Encrypted-Param", "again");
    }
    if (mode == BAD_PARAM) {
        header(h, "x-encrypted-param", "bad\r\n");
    }
    if (mode == MISSING_HEADER) {
        header(h, NULL, NULL);
    }
    if (mode == BIG_HEADER) {
        char *v = __real_malloc(8193);
        memset(v, 'x', 8192);
        v[8192] = 0;
        header(h, "Large", v);
        free(v);
    }
    if (mode == EMPTY) {
        h->complete = true;
    }
    if (mode == PREFETCH) {
        data(h, 13);
        h->cached = true;
    }
    return response_size;
}

int esp_http_client_read(esp_http_client_handle_t h, char *out, int size)
{
    (void)out;
    assert(size == 2048 && !h->closed);
    if (mode == READ_FAIL) {
        return -1;
    }
    if (h->cached) {
        h->cached = false;
        return 13;
    }
    if (h->received == response_size) {
        if (mode == TRAILERS) {
            h->complete = true;
        }
        return 0;
    }
    return data(h, response_size - h->received);
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t h)
{
    return h->complete;
}

int esp_http_client_get_status_code(esp_http_client_handle_t h)
{
    (void)h;
    return mode == STATUS_ERROR ? 302 : 200;
}

static void release(claw_im_wechat_http_result_t *r)
{
    free(r->body);
    free(r->encrypted_param);
    memset(r, 0, sizeof(*r));
}

static esp_err_t sink(const unsigned char *bytes, size_t n, void *ctx)
{
    size_t *received = ctx;
    assert(n > 0 && n <= 2048);
    for (size_t i = 0; i < n; i++) {
        assert(bytes[i] == (*received + i) % 251);
    }
    *received += n;
    return ESP_OK;
}

static esp_err_t failing_sink(const unsigned char *bytes, size_t n, void *ctx)
{
    (void)bytes;
    (void)n;
    (void)ctx;
    return ESP_FAIL;
}

static esp_err_t cancel_sink(const unsigned char *bytes, size_t n, void *ctx)
{
    (void)bytes;
    (void)n;
    (void)ctx;
    cancelled = true;
    return ESP_OK;
}

static esp_err_t exchange(bool streaming, size_t maximum)
{
    size_t received = 0;
    claw_im_wechat_http_handle_t h = NULL;
    claw_im_wechat_http_result_t r = {0};
    esp_err_t err = claw_im_wechat_http_create(&(claw_im_wechat_http_config_t) {
        .url = "https://wechat.test/request",
        .method = HTTP_METHOD_POST,
        .control = &control,
        .max_response_bytes = maximum,
        .write = streaming ? sink : NULL,
        .write_ctx = &received
    },
    &h);
    if (err == ESP_OK) {
        err = claw_im_wechat_http_set_header(h, "Authorization", "Bearer test");
    }
    if (err == ESP_OK) {
        err = claw_im_wechat_http_open(h, request_size);
    }
    unsigned char bytes[997];
    for (size_t offset = 0; err == ESP_OK && offset < request_size;) {
        size_t n = request_size - offset;
        if (n > sizeof(bytes)) {
            n = sizeof(bytes);
        }
        for (size_t i = 0; i < n; i++) {
            bytes[i] = (offset + i) % 251;
        }
        err = claw_im_wechat_http_write(h, bytes, n);
        offset += n;
    }
    if (err == ESP_OK) {
        err = claw_im_wechat_http_finish(h, &r);
    }
    if (err == ESP_OK) {
        assert(r.status == 200 && r.encrypted_param && !strcmp(r.encrypted_param, "safe+query/param=="));
        assert(r.body_bytes == (mode == EMPTY ? 0 : response_size));
        if (streaming) {
            assert(!r.body && received == r.body_bytes);
        } else {
            for (size_t i = 0; i < r.body_bytes; i++) {
                assert((unsigned char)r.body[i] == i % 251);
            }
            if (r.body) {
                assert(!r.body[r.body_bytes]);
            }
        }
    } else {
        assert(!r.body && !r.encrypted_param && !r.body_bytes);
    }
    release(&r);
    claw_im_wechat_http_delete(h);
    assert(!active);
    return err;
}

static void checks(void)
{
    claw_im_wechat_http_handle_t h = NULL;
    claw_im_wechat_http_result_t r = {0};
    claw_im_wechat_http_config_t c = {.url = "https://wechat.test/get",
                                      .method = HTTP_METHOD_GET,
                                      .timeout_ms = 40000,
                                      .long_poll = true,
                                      .control = &control
                                     };
    request_size = 0;
    response_size = 3;
    mode = GOOD;
    expected_timeout = 40000;
    assert(claw_im_wechat_http_create(&c, &h) == ESP_OK);
    expected_timeout = 0;
    assert(claw_im_wechat_http_set_header(h, "Bad Name", "x") == ESP_ERR_INVALID_ARG);
    assert(claw_im_wechat_http_set_header(h, "Okay", "bad\nheader") == ESP_ERR_INVALID_ARG);
    assert(claw_im_wechat_http_finish(h, &r) == ESP_ERR_INVALID_STATE);
    assert(claw_im_wechat_http_request(h, NULL, 0, &r) == ESP_OK);
    release(&r);
    assert(claw_im_wechat_http_open(h, 0) == ESP_ERR_INVALID_STATE);
    assert(claw_im_wechat_http_write(h, "", 0) == ESP_ERR_INVALID_STATE);
    assert(claw_im_wechat_http_finish(h, &r) == ESP_ERR_INVALID_STATE);
    assert(claw_im_wechat_http_set_header(h, "X", "v") == ESP_ERR_INVALID_STATE);
    claw_im_wechat_http_delete(h);
    const char *urls[] = {"http://wechat.test", "https://user:pw@wechat.test", "https://wechat.test/\r\n"};
    for (size_t i = 0; i < sizeof(urls) / sizeof(*urls); i++) {
        c.url = urls[i];
        h = (void *)1;
        assert(claw_im_wechat_http_create(&c, &h) != ESP_OK && !h);
    }
    c.url = "https://wechat.test";
    c.timeout_ms = 60001;
    assert(claw_im_wechat_http_create(&c, &h) == ESP_ERR_INVALID_ARG);
    c.timeout_ms = 40000;
    c.max_response_bytes = CLAW_IM_WECHAT_HTTP_MAX_BYTES + 1;
    assert(claw_im_wechat_http_create(&c, &h) == ESP_ERR_INVALID_ARG);
    c.max_response_bytes = 0;
    claw_im_gateway_control_t parent = {.deadline_us = now + 1234000};
    c.control = &parent;
    expected_timeout = 1234;
    assert(claw_im_wechat_http_create(&c, &h) == ESP_OK);
    expected_timeout = 0;
    claw_im_wechat_http_delete(h);
    parent.deadline_us = now;
    assert(claw_im_wechat_http_create(&c, &h) == ESP_ERR_TIMEOUT);
    c.control = &control;
    c.write = failing_sink;
    assert(claw_im_wechat_http_create(&c, &h) == ESP_OK);
    assert(claw_im_wechat_http_request(h, NULL, 0, &r) == ESP_FAIL);
    claw_im_wechat_http_delete(h);
    c.write = cancel_sink;
    assert(claw_im_wechat_http_create(&c, &h) == ESP_OK);
    assert(claw_im_wechat_http_request(h, NULL, 0, &r) == CLAW_IM_ERR_CANCELLED);
    claw_im_wechat_http_delete(h);
    cancelled = false;
    assert(!active);
}

int main(void)
{
    largest = 0;
    assert(exchange(true, 300000) == ESP_OK && largest < 8192);
    assert(exchange(false, 300000) == ESP_OK);
    assert(exchange(false, 0) == ESP_ERR_INVALID_SIZE);
    for (mode = EMPTY; mode <= WRITE_OVERFLOW; mode++) {
        if (mode == PREFETCH) {
            response_size = 1000;
        } else {
            response_size = 200003;
        }
        int before = closes;
        esp_err_t err = exchange(true, 300000);
        if (mode == EMPTY || mode == PREFETCH || mode == TRAILERS) {
            assert(err == ESP_OK);
        } else {
            assert(err != ESP_OK);
            if (mode != INIT_FAIL) {
                assert(closes > before);
            }
        }
        cancelled = false;
        now = 1000000;
    }
    mode = GOOD;
    response_size = 10000;
    for (int point = 0; point < 16; point++) {
        budget = point;
        allocation_failed = false;
        esp_err_t err = exchange(false, 300000);
        budget = -1;
        if (allocation_failed) {
            assert(err == ESP_ERR_NO_MEM);
        } else {
            assert(err == ESP_OK);
            break;
        }
    }
    checks();
    // A chunked response may deliver only trailers in the final read: zero bytes with complete=true is valid.
    json_reply = true;
    mode = TRAILERS;
    request_size = 0;
    response_size = 2;
    im_http_handle_t shared = NULL;
    cJSON *json = NULL;
    assert(im_http_create(&(im_http_config_t) {
        .url = "https://wechat.test", .method = HTTP_METHOD_POST
    }, &shared) ==
    ESP_OK);
    assert(im_http_open(shared, 0) == ESP_OK && im_http_read_json(shared, &json) == ESP_OK && cJSON_IsObject(json));
    cJSON_Delete(json);
    im_http_delete(shared);
    assert(!active);
    puts("WeChat bounded HTTP tests passed");
    return 0;
}
