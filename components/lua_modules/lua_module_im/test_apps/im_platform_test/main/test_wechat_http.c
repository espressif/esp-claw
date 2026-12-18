/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "im_http.h"
#include "im_platform_mock.h"
#include "unity.h"
#include "wechat_http.h"

#include <stdlib.h>
#include <string.h>

static int64_t s_now = 1000000;
static bool s_cancelled;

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

static int s_mode;
static int s_calls;
static int s_active;
static int s_closes;
static int s_expected_timeout;
static bool s_json_reply;
static size_t s_response_size = 200003;
static size_t s_request_size = 200003;

typedef struct {
    esp_http_client_config_t config;
    size_t written;
    size_t received;
    int expected;
    bool closed;
    bool complete;
    bool cached;
    unsigned char data[2048];
} wechat_http_mock_t;

static int64_t mock_time(void)
{
    return s_now;
}

static const char *mock_err_name(esp_err_t err)
{
    (void)err;
    return "host-error";
}

static bool stop_requested(void *ctx)
{
    (void)ctx;
    return s_cancelled;
}

static const claw_im_gateway_control_t s_control = {.stop_requested = stop_requested};

static esp_http_client_handle_t mock_http_init(const esp_http_client_config_t *c)
{
    TEST_ASSERT_TRUE(c->disable_auto_redirect && c->crt_bundle_attach &&
                     c->buffer_size == 2048 && c->timeout_ms > 0);
    if (s_expected_timeout) {
        TEST_ASSERT_EQUAL(s_expected_timeout, c->timeout_ms);
    }
    if (s_mode == INIT_FAIL) {
        return NULL;
    }
    wechat_http_mock_t *h = im_mock_real_malloc(sizeof(*h));
    TEST_ASSERT_NOT_NULL(h);
    memset(h, 0, sizeof(*h));
    h->config = *c;
    s_active++;
    return (esp_http_client_handle_t)h;
}

static esp_err_t mock_http_cleanup(esp_http_client_handle_t handle)
{
    im_mock_real_free(handle);
    s_active--;
    return ESP_OK;
}

static esp_err_t mock_http_close(esp_http_client_handle_t handle)
{
    wechat_http_mock_t *h = (wechat_http_mock_t *)handle;
    if (!h->closed) {
        h->closed = true;
        s_closes++;
        esp_http_client_event_t e = {
            .client = handle,
            .user_data = h->config.user_data,
            .event_id = HTTP_EVENT_DISCONNECTED,
        };
        TEST_ASSERT_EQUAL(ESP_OK, h->config.event_handler(&e));
    }
    return ESP_OK;
}

static esp_err_t mock_http_set_timeout_ms(esp_http_client_handle_t handle, int timeout)
{
    wechat_http_mock_t *h = (wechat_http_mock_t *)handle;
    TEST_ASSERT_TRUE(timeout > 0 && timeout <= h->config.timeout_ms);
    return s_mode == TIMEOUT_FAIL ? ESP_FAIL : ESP_OK;
}

static esp_err_t mock_http_set_header(esp_http_client_handle_t handle, const char *key, const char *value)
{
    (void)handle;
    TEST_ASSERT_TRUE(key && value);
    return s_mode == HEADER_FAIL ? ESP_FAIL : ESP_OK;
}

static esp_err_t mock_http_open(esp_http_client_handle_t handle, int length)
{
    wechat_http_mock_t *h = (wechat_http_mock_t *)handle;
    TEST_ASSERT_FALSE(h->closed);
    TEST_ASSERT_EQUAL(s_request_size, (size_t)length);
    h->expected = length;
    s_calls++;
    return s_mode == OPEN_FAIL ? ESP_FAIL : ESP_OK;
}

static esp_err_t mock_http_set_post_field(esp_http_client_handle_t handle, const char *data, int size)
{
    (void)handle;
    (void)data;
    (void)size;
    TEST_FAIL_MESSAGE("unexpected set_post_field");
    return ESP_FAIL;
}

static int mock_http_write(esp_http_client_handle_t handle, const char *data, int n)
{
    wechat_http_mock_t *h = (wechat_http_mock_t *)handle;
    TEST_ASSERT_TRUE(n > 0 && n <= 2048 && !h->closed);
    if (s_mode == WRITE_FAIL) {
        return -1;
    }
    if (s_mode == WRITE_OVERFLOW) {
        return n + 1;
    }
    if (n > 17) {
        n = 17; /* Production must handle partial writes without replaying bytes. */
    }
    for (int i = 0; i < n; i++) {
        TEST_ASSERT_EQUAL((h->written + (size_t)i) % 251, (unsigned char)data[i]);
    }
    h->written += (size_t)n;
    TEST_ASSERT_TRUE(h->written <= (size_t)h->expected);
    return n;
}

static void emit_header(wechat_http_mock_t *h, const char *key, const char *value)
{
    esp_http_client_event_t e = {
        .client = (esp_http_client_handle_t)h,
        .user_data = h->config.user_data,
        .event_id = HTTP_EVENT_ON_HEADER,
        .header_key = (char *)key,
        .header_value = (char *)value,
    };
    (void)h->config.event_handler(&e); /* Real SDK ignores the callback's return code. */
}

static int emit_data(wechat_http_mock_t *h, size_t n)
{
    if (n > sizeof(h->data)) {
        n = sizeof(h->data);
    }
    for (size_t i = 0; i < n; i++) {
        h->data[i] = s_json_reply ? (unsigned char)"{}"[h->received + i] : (unsigned char)((h->received + i) % 251);
    }
    esp_http_client_event_t e = {
        .client = (esp_http_client_handle_t)h,
        .user_data = h->config.user_data,
        .event_id = HTTP_EVENT_ON_DATA,
        .data = h->data,
        .data_len = (int)n,
    };
    if (s_mode == BAD_DATA) {
        e.data = NULL;
        e.data_len = -1;
    }
    if (s_mode == CANCEL_DATA) {
        s_cancelled = true;
    }
    if (s_mode == EXPIRE_DATA) {
        s_now += 61000000;
    }
    (void)h->config.event_handler(&e);
    h->received += n;
    if (h->received == s_response_size && s_mode != INCOMPLETE && s_mode != TRAILERS) {
        h->complete = true;
    }
    return (int)n;
}

static int64_t mock_http_fetch_headers(esp_http_client_handle_t handle)
{
    wechat_http_mock_t *h = (wechat_http_mock_t *)handle;
    TEST_ASSERT_EQUAL((size_t)h->expected, h->written);
    if (s_mode == FETCH_FAIL) {
        return -1;
    }
    emit_header(h, "x-encrypted-param", "safe+query/param==");
    if (s_mode == DUP_PARAM) {
        emit_header(h, "X-Encrypted-Param", "again");
    }
    if (s_mode == BAD_PARAM) {
        emit_header(h, "x-encrypted-param", "bad\r\n");
    }
    if (s_mode == MISSING_HEADER) {
        emit_header(h, NULL, NULL);
    }
    if (s_mode == BIG_HEADER) {
        char *v = im_mock_real_malloc(8193);
        TEST_ASSERT_NOT_NULL(v);
        memset(v, 'x', 8192);
        v[8192] = 0;
        emit_header(h, "Large", v);
        im_mock_real_free(v);
    }
    if (s_mode == EMPTY) {
        h->complete = true;
    }
    if (s_mode == PREFETCH) {
        emit_data(h, 13);
        h->cached = true;
    }
    return (int64_t)s_response_size;
}

static int mock_http_read(esp_http_client_handle_t handle, char *out, int size)
{
    (void)out;
    wechat_http_mock_t *h = (wechat_http_mock_t *)handle;
    TEST_ASSERT_TRUE(size == 2048 && !h->closed);
    if (s_mode == READ_FAIL) {
        return -1;
    }
    if (h->cached) {
        h->cached = false;
        return 13;
    }
    if (h->received == s_response_size) {
        if (s_mode == TRAILERS) {
            h->complete = true;
        }
        return 0;
    }
    return emit_data(h, s_response_size - h->received);
}

static bool mock_http_is_complete(esp_http_client_handle_t handle)
{
    wechat_http_mock_t *h = (wechat_http_mock_t *)handle;
    return h->complete;
}

static int mock_http_get_status_code(esp_http_client_handle_t handle)
{
    (void)handle;
    return s_mode == STATUS_ERROR ? 302 : 200;
}

static const im_http_mock_ops_t s_http_ops = {
    .init = mock_http_init,
    .cleanup = mock_http_cleanup,
    .close = mock_http_close,
    .set_timeout_ms = mock_http_set_timeout_ms,
    .set_header = mock_http_set_header,
    .set_post_field = mock_http_set_post_field,
    .open = mock_http_open,
    .write = mock_http_write,
    .fetch_headers = mock_http_fetch_headers,
    .read = mock_http_read,
    .is_complete = mock_http_is_complete,
    .get_status_code = mock_http_get_status_code,
};

static void release_result(claw_im_wechat_http_result_t *r)
{
    free(r->body);
    free(r->encrypted_param);
    memset(r, 0, sizeof(*r));
}

static esp_err_t stream_sink(const unsigned char *bytes, size_t n, void *ctx)
{
    size_t *received = ctx;
    TEST_ASSERT_TRUE(n > 0 && n <= 2048);
    for (size_t i = 0; i < n; i++) {
        TEST_ASSERT_EQUAL((*received + i) % 251, bytes[i]);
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
    s_cancelled = true;
    return ESP_OK;
}

static esp_err_t run_exchange(bool streaming, size_t maximum)
{
    size_t received = 0;
    claw_im_wechat_http_handle_t h = NULL;
    claw_im_wechat_http_result_t r = {0};
    esp_err_t err = claw_im_wechat_http_create(&(claw_im_wechat_http_config_t) {
        .url = "https://wechat.test/request",
        .method = HTTP_METHOD_POST,
        .control = &s_control,
        .max_response_bytes = maximum,
        .write = streaming ? stream_sink : NULL,
        .write_ctx = &received,
    }, &h);
    if (err == ESP_OK) {
        err = claw_im_wechat_http_set_header(h, "Authorization", "Bearer test");
    }
    if (err == ESP_OK) {
        err = claw_im_wechat_http_open(h, s_request_size);
    }
    unsigned char bytes[997];
    for (size_t offset = 0; err == ESP_OK && offset < s_request_size;) {
        size_t n = s_request_size - offset;
        if (n > sizeof(bytes)) {
            n = sizeof(bytes);
        }
        for (size_t i = 0; i < n; i++) {
            bytes[i] = (unsigned char)((offset + i) % 251);
        }
        err = claw_im_wechat_http_write(h, bytes, n);
        offset += n;
    }
    if (err == ESP_OK) {
        err = claw_im_wechat_http_finish(h, &r);
    }
    int prev_budget = im_mock_alloc_set_budget(-1);
    if (err == ESP_OK) {
        TEST_ASSERT_EQUAL(200, r.status);
        TEST_ASSERT_NOT_NULL(r.encrypted_param);
        TEST_ASSERT_EQUAL_STRING("safe+query/param==", r.encrypted_param);
        TEST_ASSERT_EQUAL(s_mode == EMPTY ? 0 : s_response_size, r.body_bytes);
        if (streaming) {
            TEST_ASSERT_NULL(r.body);
            TEST_ASSERT_EQUAL(r.body_bytes, received);
        } else {
            for (size_t i = 0; i < r.body_bytes; i++) {
                TEST_ASSERT_EQUAL(i % 251, (unsigned char)r.body[i]);
            }
            if (r.body) {
                TEST_ASSERT_EQUAL('\0', r.body[r.body_bytes]);
            }
        }
    } else {
        TEST_ASSERT_TRUE(!r.body && !r.encrypted_param && !r.body_bytes);
    }
    release_result(&r);
    claw_im_wechat_http_delete(h);
    TEST_ASSERT_EQUAL(0, s_active);
    im_mock_alloc_set_budget(prev_budget);
    return err;
}

static void run_checks(void)
{
    claw_im_wechat_http_handle_t h = NULL;
    claw_im_wechat_http_result_t r = {0};
    claw_im_wechat_http_config_t c = {
        .url = "https://wechat.test/get",
        .method = HTTP_METHOD_GET,
        .timeout_ms = 40000,
        .long_poll = true,
        .control = &s_control,
    };
    s_request_size = 0;
    s_response_size = 3;
    s_mode = GOOD;
    s_expected_timeout = 40000;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_http_create(&c, &h));
    s_expected_timeout = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_http_set_header(h, "Bad Name", "x"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_http_set_header(h, "Okay", "bad\nheader"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_http_finish(h, &r));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_http_request(h, NULL, 0, &r));
    release_result(&r);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_http_open(h, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_http_write(h, "", 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_http_finish(h, &r));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_http_set_header(h, "X", "v"));
    claw_im_wechat_http_delete(h);

    const char *urls[] = {"http://wechat.test", "https://user:pw@wechat.test", "https://wechat.test/\r\n"};
    for (size_t i = 0; i < sizeof(urls) / sizeof(*urls); i++) {
        c.url = urls[i];
        h = (void *)1;
        TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_wechat_http_create(&c, &h));
        TEST_ASSERT_NULL(h);
    }
    c.url = "https://wechat.test";
    c.timeout_ms = 60001;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_http_create(&c, &h));
    c.timeout_ms = 40000;
    c.max_response_bytes = CLAW_IM_WECHAT_HTTP_MAX_BYTES + 1;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_http_create(&c, &h));
    c.max_response_bytes = 0;

    claw_im_gateway_control_t parent = {.deadline_us = s_now + 1234000};
    c.control = &parent;
    s_expected_timeout = 1234;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_http_create(&c, &h));
    s_expected_timeout = 0;
    claw_im_wechat_http_delete(h);

    parent.deadline_us = s_now;
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_wechat_http_create(&c, &h));
    c.control = &s_control;
    c.write = failing_sink;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_http_create(&c, &h));
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_wechat_http_request(h, NULL, 0, &r));
    claw_im_wechat_http_delete(h);

    c.write = cancel_sink;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_http_create(&c, &h));
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_wechat_http_request(h, NULL, 0, &r));
    claw_im_wechat_http_delete(h);
    s_cancelled = false;
    TEST_ASSERT_EQUAL(0, s_active);
}

TEST_CASE("wechat bounded HTTP streaming, header guards and OOM", "[im_platform][wechat_http]")
{
    s_now = 1000000;
    s_cancelled = false;
    s_mode = GOOD;
    s_calls = 0;
    s_active = 0;
    s_closes = 0;
    s_expected_timeout = 0;
    s_json_reply = false;
    s_response_size = 200003;
    s_request_size = 200003;

    im_mock_set_time_fn(mock_time);
    im_mock_set_err_name_fn(mock_err_name);
    im_mock_set_http_ops(&s_http_ops);
    im_mock_alloc_set_track_largest(true);

    TEST_ASSERT_EQUAL(ESP_OK, run_exchange(true, 300000));
    TEST_ASSERT_TRUE(im_mock_alloc_largest() < 8192);
    im_mock_alloc_set_track_largest(false);
    TEST_ASSERT_EQUAL(ESP_OK, run_exchange(false, 300000));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, run_exchange(false, 0));

    for (s_mode = EMPTY; s_mode <= WRITE_OVERFLOW; s_mode++) {
        if (s_mode == PREFETCH) {
            s_response_size = 1000;
        } else {
            s_response_size = 200003;
        }
        int before = s_closes;
        esp_err_t err = run_exchange(true, 300000);
        if (s_mode == EMPTY || s_mode == PREFETCH || s_mode == TRAILERS) {
            TEST_ASSERT_EQUAL(ESP_OK, err);
        } else {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
            if (s_mode != INIT_FAIL) {
                TEST_ASSERT_TRUE(s_closes > before);
            }
        }
        s_cancelled = false;
        s_now = 1000000;
    }

    s_mode = GOOD;
    s_response_size = 10000;
    bool finished = false;
    for (int point = 0; point < 16; point++) {
        im_mock_alloc_start_budget(point);
        esp_err_t err = run_exchange(false, 300000);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, err);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            finished = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(finished);

    run_checks();

    /* A chunked response may deliver only trailers in the final read: zero bytes with complete=true is valid. */
    s_json_reply = true;
    s_mode = TRAILERS;
    s_request_size = 0;
    s_response_size = 2;
    im_http_handle_t shared = NULL;
    cJSON *json = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, im_http_create(&(im_http_config_t) {
        .url = "https://wechat.test",
        .method = HTTP_METHOD_POST,
    }, &shared));
    TEST_ASSERT_EQUAL(ESP_OK, im_http_open(shared, 0));
    TEST_ASSERT_EQUAL(ESP_OK, im_http_read_json(shared, &json));
    TEST_ASSERT_TRUE(cJSON_IsObject(json));
    cJSON_Delete(json);
    im_http_delete(shared);
    TEST_ASSERT_EQUAL(0, s_active);
}
