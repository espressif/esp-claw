/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_im_wechat_qr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "im_platform_mock.h"
#include "unity.h"
#include "wechat_api.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define QR_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)

static atomic_int s_active;
static atomic_int s_begins;
static atomic_int s_polls;
static atomic_int s_mode;
static atomic_int s_block_kind;
static atomic_bool s_blocked;
static atomic_bool s_release_http;
static atomic_bool s_fail_task;
static atomic_llong s_time_bias;
static atomic_uint s_random_seq = 1;

static int64_t mock_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000 + atomic_load(&s_time_bias);
}

static const char *mock_err_name(esp_err_t e)
{
    (void)e;
    return "host-error";
}

static uint32_t mock_random(void)
{
    return atomic_fetch_add(&s_random_seq, 1);
}

static bool task_gate(const claw_task_config_t *c, TaskHandle_t *out)
{
    TEST_ASSERT_TRUE(!out && c->stack_size >= 6144);
    return !atomic_load(&s_fail_task);
}

enum { GOOD, EXPIRED, REDIRECT, BAD_REDIRECT, MISSING_TOKEN, DUP_TOKEN, BAD_TOKEN, TIMEOUT, BAD_CODE };

typedef struct {
    esp_http_client_config_t config;
    bool complete;
    bool closed;
} wechat_qr_http_t;

static esp_http_client_handle_t mock_http_init(const esp_http_client_config_t *c)
{
    TEST_ASSERT_TRUE(c->disable_auto_redirect && c->crt_bundle_attach && c->method == HTTP_METHOD_GET);
    TEST_ASSERT_TRUE(c->timeout_ms > 0 &&
                     c->timeout_ms <= (strstr(c->url, "get_qrcode_status") ? 35000 : 2000));
    wechat_qr_http_t *h = im_mock_real_malloc(sizeof(*h));
    TEST_ASSERT_NOT_NULL(h);
    memset(h, 0, sizeof(*h));
    h->config = *c;
    atomic_fetch_add(&s_active, 1);
    return (esp_http_client_handle_t)h;
}

static esp_err_t mock_http_cleanup(esp_http_client_handle_t h)
{
    im_mock_real_free(h);
    atomic_fetch_sub(&s_active, 1);
    return ESP_OK;
}

static esp_err_t mock_http_close(esp_http_client_handle_t handle)
{
    wechat_qr_http_t *h = (wechat_qr_http_t *)handle;
    h->closed = true;
    return ESP_OK;
}

static esp_err_t mock_http_set_timeout_ms(esp_http_client_handle_t handle, int ms)
{
    wechat_qr_http_t *h = (wechat_qr_http_t *)handle;
    TEST_ASSERT_TRUE(ms > 0 && ms <= h->config.timeout_ms);
    return ESP_OK;
}

static esp_err_t mock_http_set_header(esp_http_client_handle_t h, const char *key, const char *value)
{
    (void)h;
    TEST_ASSERT_TRUE(value && *value);
    TEST_ASSERT_TRUE(strcmp(key, "Authorization") != 0 && strcmp(key, "AuthorizationType") != 0);
    return ESP_OK;
}

static esp_err_t mock_http_open(esp_http_client_handle_t h, int size)
{
    (void)h;
    TEST_ASSERT_EQUAL(0, size);
    return ESP_OK;
}

static int mock_http_write(esp_http_client_handle_t h, const char *bytes, int size)
{
    (void)h;
    (void)bytes;
    (void)size;
    TEST_FAIL_MESSAGE("unexpected write");
    return -1;
}

static int64_t mock_http_fetch_headers(esp_http_client_handle_t handle)
{
    wechat_qr_http_t *h = (wechat_qr_http_t *)handle;
    bool begin = strstr(h->config.url, "get_bot_qrcode") != NULL;
    bool two = strstr(h->config.url, "/two/") != NULL;
    int n = atomic_fetch_add(begin ? &s_begins : &s_polls, 1) + 1;
    int kind = begin ? 1 : 2;
    if (atomic_compare_exchange_strong(&s_block_kind, &kind, 0)) {
        atomic_store(&s_blocked, true);
        while (!atomic_load(&s_release_http)) {
            QR_DELAY_MS(1); /* SDK can outlast the host's stop deadline. */
        }
    }
    const char *reply = NULL;
    if (begin) {
        reply = "{\"qrcode\":\"code+/?&\",\"qrcode_img_content\":\"https://qr.test/image\"}";
    } else {
        TEST_ASSERT_NOT_NULL(strstr(h->config.url, "qrcode=code%2B%2F%3F%26"));
        reply = two ?
                "{\"status\":\"confirmed\",\"bot_token\":\"two-token\",\"ilink_bot_id\":\"bot-two\"}" :
                "{\"status\":\"confirmed\",\"bot_token\":\"one-token\",\"ilink_bot_id\":\"bot-one\","
                "\"ilink_user_id\":\"user-one\"}";
    }
    int fault = atomic_load(&s_mode);
    if (begin && fault == BAD_CODE) {
        reply = "{\"qrcode\":false,\"qrcode_img_content\":\"qr\"}";
    }
    if (!begin && fault == EXPIRED) {
        reply = "{\"status\":\"expired\"}";
    }
    if (!begin && fault == BAD_REDIRECT) {
        reply = "{\"status\":\"scaned_but_redirect\",\"redirect_host\":\"evil.test/path\"}";
    }
    if (!begin && fault == MISSING_TOKEN) {
        reply = "{\"status\":\"confirmed\",\"ilink_bot_id\":\"bot\"}";
    }
    if (!begin && fault == DUP_TOKEN) {
        reply = "{\"status\":\"confirmed\",\"bot_token\":\"one\",\"bot_token\":\"two\",\"ilink_bot_id\":\"bot\"}";
    }
    if (!begin && fault == BAD_TOKEN) {
        reply = "{\"status\":\"confirmed\",\"bot_token\":\"a\\r\\nb\",\"ilink_bot_id\":\"bot\"}";
    }
    if (!begin && fault == REDIRECT) {
        if (n == 1) {
            reply = "{\"status\":\"wait\"}";
        } else if (n == 2) {
            reply = "{\"status\":\"scanned\"}";
        } else if (n == 3) {
            reply = "{\"status\":\"scaned_but_redirect\",\"redirect_host\":\"redirect.test\"}";
        } else {
            TEST_ASSERT_NOT_NULL(strstr(h->config.url, "https://redirect.test/"));
        }
    }
    if (!begin && fault == TIMEOUT && n == 1) {
        /* A socket timeout does not itself expire a five-minute QR code. */
        atomic_fetch_add(&s_time_bias, 36000000);
        return -1;
    }
    esp_http_client_event_t e = {
        .client = handle,
        .user_data = h->config.user_data,
        .event_id = HTTP_EVENT_ON_DATA,
        .data = (void *)reply,
        .data_len = (int)strlen(reply),
    };
    (void)h->config.event_handler(&e);
    h->complete = true;
    return (int64_t)strlen(reply);
}

static int mock_http_read(esp_http_client_handle_t h, char *b, int n)
{
    (void)h;
    (void)b;
    (void)n;
    TEST_FAIL_MESSAGE("unexpected read");
    return -1;
}

static bool mock_http_is_complete(esp_http_client_handle_t handle)
{
    wechat_qr_http_t *h = (wechat_qr_http_t *)handle;
    return h->complete;
}

static int mock_http_get_status_code(esp_http_client_handle_t h)
{
    (void)h;
    return 200;
}

static const im_http_mock_ops_t s_http_ops = {
    .init = mock_http_init,
    .cleanup = mock_http_cleanup,
    .close = mock_http_close,
    .set_timeout_ms = mock_http_set_timeout_ms,
    .set_header = mock_http_set_header,
    .open = mock_http_open,
    .write = mock_http_write,
    .fetch_headers = mock_http_fetch_headers,
    .read = mock_http_read,
    .is_complete = mock_http_is_complete,
    .get_status_code = mock_http_get_status_code,
};

static void reset_state(void)
{
    TEST_ASSERT_EQUAL(0, atomic_load(&s_active));
    TEST_ASSERT_EQUAL_UINT(0, im_mock_claw_task_count());
    atomic_store(&s_mode, GOOD);
    atomic_store(&s_begins, 0);
    atomic_store(&s_polls, 0);
    atomic_store(&s_block_kind, 0);
    atomic_store(&s_blocked, false);
    atomic_store(&s_release_http, false);
    atomic_store(&s_fail_task, false);
    atomic_store(&s_time_bias, 0);
}

static claw_im_wechat_qr_handle_t create_qr(const char *base)
{
    claw_im_wechat_qr_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_create(&(claw_im_wechat_qr_config_t) {
        .base_url = base,
    }, &h));
    return h;
}

static void wait_blocked(void)
{
    for (int i = 0; i < 6000 && !atomic_load(&s_blocked); i++) {
        QR_DELAY_MS(1);
    }
    TEST_ASSERT_TRUE(atomic_load(&s_blocked));
}

static void wait_status(claw_im_wechat_qr_handle_t h, const char *expected, claw_im_wechat_qr_status_t *s)
{
    for (int i = 0; i < 6500; i++) {
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_get_status(h, s));
        if (!strcmp(s->status, expected)) {
            return;
        }
        QR_DELAY_MS(1);
    }
    TEST_ASSERT_EQUAL_STRING(expected, s->status);
}

static void dispose_qr(claw_im_wechat_qr_handle_t h)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_stop(h, 1000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_delete(h));
}

TEST_CASE("wechat QR login lifecycle, cancellation, redirects and OOM", "[im_platform][wechat_qr]")
{
    atomic_store(&s_active, 0);
    atomic_store(&s_random_seq, 1);

    im_mock_set_time_fn(mock_time);
    im_mock_set_err_name_fn(mock_err_name);
    im_mock_set_random_fn(mock_random);
    im_mock_set_task_gate(task_gate);
    im_mock_set_http_ops(&s_http_ops);

    claw_im_wechat_qr_status_t *s = im_mock_real_malloc(sizeof(*s));
    TEST_ASSERT_NOT_NULL(s);

    /* QR GET endpoints never attach the stored messaging token; arguments and parent deadlines still apply. */
    claw_im_wechat_api_handle_t api = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_api_create(&(claw_im_wechat_api_config_t) {
        .token = "secret",
        .base_url = "https://api.test/one",
    }, &api));
    cJSON *result = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_api_get_qrcode(api, NULL, &result));
    cJSON_Delete(result);
    result = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      claw_im_wechat_api_get_qr_status(api, "http://bad.test", "code", NULL, &result));
    TEST_ASSERT_NULL(result);
    claw_im_gateway_control_t expired = {.deadline_us = mock_time() - 1};
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_wechat_api_get_qrcode(api, &expired, &result));
    TEST_ASSERT_NULL(result);

    int failed = 0;
    for (int i = 0; i < 50; i++) {
        im_mock_alloc_start_budget(i);
        esp_err_t err = claw_im_wechat_api_get_qrcode(api, NULL, &result);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
            TEST_ASSERT_NULL(result);
            failed++;
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            cJSON_Delete(result);
            result = NULL;
        }
        TEST_ASSERT_EQUAL(0, atomic_load(&s_active));
    }
    TEST_ASSERT_TRUE(failed > 10);
    claw_im_wechat_api_delete(api);

    for (int i = 0; i < 9; i++) {
        claw_im_wechat_qr_handle_t h = NULL;
        im_mock_alloc_start_budget(i);
        esp_err_t err = claw_im_wechat_qr_create(&(claw_im_wechat_qr_config_t) {
            0
        }, &h);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
            TEST_ASSERT_NULL(h);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            dispose_qr(h);
        }
    }

    reset_state();
    claw_im_wechat_qr_handle_t h = create_qr("https://api.test/one");
    atomic_store(&s_fail_task, true);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_wechat_qr_start_login(h, NULL, false));
    wait_status(h, "error", s);
    TEST_ASSERT_FALSE(s->active);
    atomic_store(&s_fail_task, false);

    atomic_store(&s_block_kind, 1);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_start_login(h, "account", false));
    wait_blocked();
    wait_status(h, "starting", s);
    char key[64];
    strcpy(key, s->session_key);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_start_login(h, NULL, false));
    wait_status(h, "starting", s);
    TEST_ASSERT_EQUAL_STRING(key, s->session_key);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_start_login(h, NULL, true));
    wait_status(h, "starting", s);
    TEST_ASSERT_TRUE(strcmp(key, s->session_key) != 0 && !s->token[0]);
    atomic_store(&s_release_http, true);
    wait_status(h, "confirmed", s);
    TEST_ASSERT_EQUAL(2, atomic_load(&s_begins));
    TEST_ASSERT_EQUAL_STRING("one-token", s->token);
    dispose_qr(h);
    im_mock_wait_claw_tasks();

    reset_state();
    h = create_qr("https://api.test/one");
    atomic_store(&s_block_kind, 2);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_start_login(h, NULL, false));
    wait_blocked();
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_cancel_login(h));
    wait_status(h, "cancelled", s);
    TEST_ASSERT_TRUE(!s->active && !s->completed && !s->token[0]);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_start_login(h, NULL, false));
    wait_status(h, "starting", s);
    atomic_store(&s_release_http, true);
    wait_status(h, "confirmed", s);
    TEST_ASSERT_TRUE(atomic_load(&s_begins) == 2 && atomic_load(&s_polls) == 2);
    dispose_qr(h);
    im_mock_wait_claw_tasks();

    reset_state();
    h = create_qr(NULL);
    atomic_store(&s_block_kind, 1);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_start_login(h, NULL, false));
    wait_blocked();
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_wechat_qr_stop(h, 10));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_qr_delete(h));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_qr_start_login(h, NULL, true));
    atomic_store(&s_release_http, true);
    dispose_qr(h);
    im_mock_wait_claw_tasks();

    const int scenarios[] = {EXPIRED, REDIRECT, BAD_REDIRECT, MISSING_TOKEN, DUP_TOKEN, BAD_TOKEN, TIMEOUT, BAD_CODE};
    for (unsigned i = 0; i < sizeof(scenarios) / sizeof(*scenarios); i++) {
        reset_state();
        atomic_store(&s_mode, scenarios[i]);
        h = create_qr("https://api.test/one");
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_start_login(h, NULL, false));
        int cur_mode = atomic_load(&s_mode);
        const char *expected = cur_mode == EXPIRED ? "expired" :
                               (cur_mode == REDIRECT || cur_mode == TIMEOUT ? "confirmed" : "error");
        wait_status(h, expected, s);
        TEST_ASSERT_FALSE(s->active);
        if (cur_mode == REDIRECT) {
            TEST_ASSERT_EQUAL_STRING("https://redirect.test", s->base_url);
        }
        if (cur_mode == TIMEOUT) {
            TEST_ASSERT_EQUAL(1, atomic_load(&s_begins));
        }
        if (cur_mode == EXPIRED) {
            TEST_ASSERT_EQUAL(3, atomic_load(&s_begins));
        }
        if (!strcmp(expected, "error")) {
            TEST_ASSERT_TRUE(!s->token[0] && !s->completed);
        }
        dispose_qr(h);
        im_mock_wait_claw_tasks();
    }

    reset_state();
    h = create_qr("https://api.test/one");
    claw_im_wechat_qr_handle_t two = create_qr("https://api.test/two");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_start_login(h, NULL, false));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_qr_start_login(two, NULL, false));
    wait_status(h, "confirmed", s);
    TEST_ASSERT_EQUAL_STRING("one-token", s->token);
    dispose_qr(h);
    wait_status(two, "confirmed", s);
    TEST_ASSERT_EQUAL_STRING("two-token", s->token);
    TEST_ASSERT_EQUAL_STRING("https://api.test/two", s->base_url);
    dispose_qr(two);
    im_mock_wait_claw_tasks();

    im_mock_real_free(s);
}
