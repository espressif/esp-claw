/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_json.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "im_platform_mock.h"
#include "unity.h"
#include "wechat_api.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

static atomic_int s_mode;
static atomic_int s_active;
static atomic_int s_calls;
static atomic_int s_polls;
static atomic_int s_sends;
static atomic_int s_uploads;
static atomic_int s_negotiations;
static atomic_int s_text_bytes;
static atomic_bool s_cancelled;
static int64_t s_now = 1000000;
static int64_t s_response_delay;
static atomic_uint s_random_seq = 1;

enum {
    GOOD,
    BAD_CODE,
    FRACTIONAL_CODE,
    DUP_CODE,
    EMPTY_REPLY,
    BAD_JSON,
    SPLIT_FAIL,
    UPLOAD_FAIL,
    SEND_IMAGE_FAIL,
    BAD_UPLOAD_URL,
    CANCEL_REPLY,
    LARGE_ID_REPLY
};

static StaticSemaphore_t s_history_mutex_buf;
static SemaphoreHandle_t s_history_mutex;
static char s_collected[65537];
static char s_last_id[32];
static char s_image_key[45];
static int s_history[32];
static int s_history_count;
static const char *s_expected_context;

typedef struct {
    esp_http_client_config_t config;
    char *body;
    char auth[64];
    char uin[32];
    size_t written;
    size_t size;
    bool complete;
    bool closed;
    bool cdn;
} wechat_api_http_t;

static int64_t mock_time(void)
{
    return s_now;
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

static void mock_fill_random(void *bytes, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        ((unsigned char *)bytes)[i] = (unsigned char)(i + 1);
    }
}

static bool stop_requested(void *ctx)
{
    (void)ctx;
    return atomic_load(&s_cancelled);
}

static const claw_im_gateway_control_t s_control = {.stop_requested = stop_requested};

static esp_http_client_handle_t mock_http_init(const esp_http_client_config_t *c)
{
    TEST_ASSERT_TRUE(c->disable_auto_redirect && c->crt_bundle_attach &&
                     c->timeout_ms > 0 && c->method == HTTP_METHOD_POST);
    bool poll = strstr(c->url, "getupdates") != NULL;
    TEST_ASSERT_TRUE(c->timeout_ms <= (poll ? 60000 : 2000));
    wechat_api_http_t *h = im_mock_real_malloc(sizeof(*h));
    TEST_ASSERT_NOT_NULL(h);
    memset(h, 0, sizeof(*h));
    h->config = *c;
    h->cdn = strstr(c->url, "cdn.test") != NULL;
    atomic_fetch_add(&s_active, 1);
    return (esp_http_client_handle_t)h;
}

static esp_err_t mock_http_cleanup(esp_http_client_handle_t handle)
{
    wechat_api_http_t *h = (wechat_api_http_t *)handle;
    im_mock_real_free(h->body);
    im_mock_real_free(h);
    atomic_fetch_sub(&s_active, 1);
    return ESP_OK;
}

static esp_err_t mock_http_close(esp_http_client_handle_t handle)
{
    wechat_api_http_t *h = (wechat_api_http_t *)handle;
    h->closed = true;
    return ESP_OK;
}

static esp_err_t mock_http_set_timeout_ms(esp_http_client_handle_t handle, int ms)
{
    wechat_api_http_t *h = (wechat_api_http_t *)handle;
    TEST_ASSERT_TRUE(ms > 0 && ms <= h->config.timeout_ms);
    return ESP_OK;
}

static esp_err_t mock_http_set_header(esp_http_client_handle_t handle, const char *k, const char *v)
{
    wechat_api_http_t *h = (wechat_api_http_t *)handle;
    TEST_ASSERT_TRUE(v && *v);
    if (!strcmp(k, "Authorization")) {
        TEST_ASSERT_TRUE(strlen(v) < sizeof(h->auth));
        strcpy(h->auth, v);
    } else if (!strcmp(k, "X-WECHAT-UIN")) {
        TEST_ASSERT_TRUE(strlen(v) < sizeof(h->uin));
        strcpy(h->uin, v);
    } else if (!strcmp(k, "iLink-App-Id")) {
        TEST_ASSERT_EQUAL_STRING("bot", v);
    } else if (!strcmp(k, "iLink-App-ClientVersion")) {
        TEST_ASSERT_EQUAL_STRING("131329", v);
    } else if (!strcmp(k, "AuthorizationType")) {
        TEST_ASSERT_EQUAL_STRING("ilink_bot_token", v);
    } else {
        TEST_ASSERT_TRUE(!strcmp(k, "Content-Type") || !strcmp(k, "SKRouteTag"));
    }
    return ESP_OK;
}

static esp_err_t mock_http_open(esp_http_client_handle_t handle, int size)
{
    wechat_api_http_t *h = (wechat_api_http_t *)handle;
    TEST_ASSERT_TRUE(size > 0);
    h->size = (size_t)size;
    h->body = im_mock_real_malloc((size_t)size + 1);
    TEST_ASSERT_NOT_NULL(h->body);
    h->body[size] = 0;
    atomic_fetch_add(&s_calls, 1);
    return ESP_OK;
}

static int mock_http_write(esp_http_client_handle_t handle, const char *bytes, int n)
{
    wechat_api_http_t *h = (wechat_api_http_t *)handle;
    TEST_ASSERT_TRUE(!h->closed && n > 0 && n <= 2048);
    if (n > 23) {
        n = 23;
    }
    TEST_ASSERT_TRUE((size_t)n <= h->size - h->written);
    memcpy(h->body + h->written, bytes, (size_t)n);
    h->written += (size_t)n;
    return n;
}

static void emit_data(wechat_api_http_t *h, const char *body)
{
    size_t n = strlen(body);
    esp_http_client_event_t e = {
        .client = (esp_http_client_handle_t)h,
        .user_data = h->config.user_data,
        .event_id = HTTP_EVENT_ON_DATA,
        .data = (void *)body,
        .data_len = (int)n,
    };
    (void)h->config.event_handler(&e);
}

static int64_t mock_http_fetch_headers(esp_http_client_handle_t handle)
{
    wechat_api_http_t *h = (wechat_api_http_t *)handle;
    TEST_ASSERT_EQUAL(h->size, h->written);
    int fault = atomic_load(&s_mode);
    int saved_budget = im_mock_alloc_set_budget(-1);
    const char *response = "{\"ret\":0}";
    if (h->cdn) {
        TEST_ASSERT_TRUE(!h->auth[0] && h->size == 32);
        atomic_fetch_add(&s_uploads, 1);
        esp_http_client_event_t e = {
            .client = handle,
            .user_data = h->config.user_data,
            .event_id = HTTP_EVENT_ON_HEADER,
            .header_key = "x-encrypted-param",
            .header_value = "download-param",
        };
        im_mock_alloc_set_budget(saved_budget);
        (void)h->config.event_handler(&e);
        h->complete = true;
        return 0;
    }
    TEST_ASSERT_TRUE(h->uin[0] && !strcmp(h->auth, strstr(h->config.url, "/two/") ? "Bearer two" : "Bearer one"));
    cJSON *body = cJSON_Parse(h->body);
    TEST_ASSERT_TRUE(cJSON_IsObject(body));
    TEST_ASSERT_TRUE(cJSON_IsObject(cJSON_GetObjectItem(body, "base_info")));
    if (strstr(h->config.url, "getupdates")) {
        TEST_ASSERT_TRUE(cJSON_IsString(cJSON_GetObjectItem(body, "get_updates_buf")));
        atomic_fetch_add(&s_polls, 1);
        response = "{\"ret\":0,\"get_updates_buf\":\"next\",\"longpolling_timeout_ms\":35000,\"msgs\":[]}";
        if (fault == LARGE_ID_REPLY) {
            response = "{\"ret\":0,\"get_updates_buf\":\"next\",\"msgs\":["
                       "{\"message_id\":9007199254740992},{\"message_id\":9007199254740993},"
                       "{\"message_id\":18446744073709551615}]}";
        }
    } else if (strstr(h->config.url, "getuploadurl")) {
        atomic_fetch_add(&s_negotiations, 1);
        TEST_ASSERT_EQUAL(17, (int)cJSON_GetObjectItem(body, "rawsize")->valuedouble);
        TEST_ASSERT_EQUAL(32, (int)cJSON_GetObjectItem(body, "filesize")->valuedouble);
        TEST_ASSERT_EQUAL(32, strlen(cJSON_GetStringValue(cJSON_GetObjectItem(body, "rawfilemd5"))));
        TEST_ASSERT_EQUAL(32, strlen(cJSON_GetStringValue(cJSON_GetObjectItem(body, "aeskey"))));
        response = fault == BAD_UPLOAD_URL ?
                   "{\"ret\":0,\"upload_full_url\":false}" : "{\"ret\":0,\"upload_param\":\"p+/=\"}";
    } else {
        TEST_ASSERT_NOT_NULL(strstr(h->config.url, "sendmessage"));
        int count = atomic_fetch_add(&s_sends, 1) + 1;
        const cJSON *msg = cJSON_GetObjectItem(body, "msg");
        const cJSON *list = cJSON_GetObjectItem(msg, "item_list");
        const cJSON *item = cJSON_GetArrayItem(list, 0);
        TEST_ASSERT_TRUE(cJSON_IsObject(msg) && cJSON_GetArraySize(list) == 1 && cJSON_IsObject(item));
        const char *context = cJSON_GetStringValue(cJSON_GetObjectItem(msg, "context_token"));
        if (s_expected_context) {
            TEST_ASSERT_TRUE(context && !strcmp(context, s_expected_context));
        } else {
            TEST_ASSERT_NULL(context);
        }
        int type = cJSON_GetObjectItem(item, "type")->valueint;
        xSemaphoreTake(s_history_mutex, portMAX_DELAY);
        TEST_ASSERT_TRUE(s_history_count < 32);
        s_history[s_history_count++] = type;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(msg, "client_id"));
        TEST_ASSERT_TRUE(id && strcmp(id, s_last_id) != 0);
        strcpy(s_last_id, id);
        if (type == 1) {
            const char *text =
                cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(item, "text_item"), "text"));
            TEST_ASSERT_TRUE(text && strlen(text) <= 4000 && claw_json_utf8_valid(text, strlen(text)));
            size_t offset = (size_t)atomic_fetch_add(&s_text_bytes, (int)strlen(text));
            TEST_ASSERT_TRUE(offset + strlen(text) <= 65536);
            memcpy(s_collected + offset, text, strlen(text));
        } else {
            TEST_ASSERT_EQUAL(2, type);
            const cJSON *image = cJSON_GetObjectItem(item, "image_item");
            const cJSON *media = cJSON_GetObjectItem(image, "media");
            TEST_ASSERT_EQUAL(32, (int)cJSON_GetObjectItem(image, "mid_size")->valuedouble);
            TEST_ASSERT_EQUAL_STRING("download-param",
                                     cJSON_GetStringValue(cJSON_GetObjectItem(media, "encrypt_query_param")));
            strcpy(s_image_key, cJSON_GetStringValue(cJSON_GetObjectItem(media, "aes_key")));
        }
        xSemaphoreGive(s_history_mutex);
        if ((fault == SPLIT_FAIL && count == 2) || (fault == SEND_IMAGE_FAIL && type == 2)) {
            response = "{\"ret\":1}";
        }
    }
    cJSON_Delete(body);
    im_mock_alloc_set_budget(saved_budget);
    if (fault == BAD_CODE) {
        response = "{\"ret\":\"0\"}";
    }
    if (fault == FRACTIONAL_CODE) {
        response = "{\"ret\":0.5}";
    }
    if (fault == DUP_CODE) {
        response = "{\"ret\":0,\"ret\":1}";
    }
    if (fault == EMPTY_REPLY) {
        response = "";
    }
    if (fault == BAD_JSON) {
        response = "true";
    }
    if (fault == CANCEL_REPLY) {
        atomic_store(&s_cancelled, true);
    }
    if (s_response_delay) {
        s_now += s_response_delay;
    }
    emit_data(h, response);
    h->complete = true;
    return (int64_t)strlen(response);
}

static int mock_http_read(esp_http_client_handle_t h, char *b, int n)
{
    (void)h;
    (void)b;
    (void)n;
    TEST_FAIL_MESSAGE("unexpected esp_http_client_read");
    return -1;
}

static bool mock_http_is_complete(esp_http_client_handle_t handle)
{
    wechat_api_http_t *h = (wechat_api_http_t *)handle;
    return h->complete;
}

static int mock_http_get_status_code(esp_http_client_handle_t handle)
{
    wechat_api_http_t *h = (wechat_api_http_t *)handle;
    return h->cdn && atomic_load(&s_mode) == UPLOAD_FAIL ? 500 : 200;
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
    atomic_store(&s_mode, GOOD);
    atomic_store(&s_cancelled, false);
    atomic_store(&s_calls, 0);
    atomic_store(&s_polls, 0);
    atomic_store(&s_sends, 0);
    atomic_store(&s_uploads, 0);
    atomic_store(&s_negotiations, 0);
    atomic_store(&s_text_bytes, 0);
    memset(s_collected, 0, sizeof(s_collected));
    memset(s_last_id, 0, sizeof(s_last_id));
    s_history_count = 0;
    s_expected_context = NULL;
    s_now = 1000000;
    s_response_delay = 0;
}

static claw_im_wechat_api_handle_t create_api(const char *token)
{
    claw_im_wechat_api_handle_t h = NULL;
    const char *base = !strcmp(token, "two") ? "https://api.test/two/" : "https://api.test/one/";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_api_create(&(claw_im_wechat_api_config_t) {
        .token = token,
        .base_url = base,
        .cdn_base_url = "https://cdn.test/c2c",
        .stop_requested = stop_requested,
    }, &h));
    return h;
}

static esp_err_t send_text(claw_im_wechat_api_handle_t h, const char *text)
{
    return claw_im_wechat_api_send_text(h, &(claw_im_gateway_message_t) {
        .chat_id = "chat",
        .message = text,
        .control = &s_control,
    }, s_expected_context);
}

static void poll_concurrently_task(void *ctx)
{
    for (int i = 0; i < 8; i++) {
        cJSON *result = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_api_poll(ctx, "cursor", 0, NULL, &result));
        cJSON_Delete(result);
    }
}

TEST_CASE("wechat API polling, chunked text, media upload and OOM", "[im_platform][wechat_api]")
{
    const char *root_dir = claw_test_runner_root();
    if (!s_history_mutex) {
        s_history_mutex = xSemaphoreCreateMutexStatic(&s_history_mutex_buf);
        TEST_ASSERT_NOT_NULL(s_history_mutex);
    }
    atomic_store(&s_active, 0);
    atomic_store(&s_random_seq, 1);
    memset(s_image_key, 0, sizeof(s_image_key));

    im_mock_set_time_fn(mock_time);
    im_mock_set_err_name_fn(mock_err_name);
    im_mock_set_random_fn(mock_random);
    im_mock_set_fill_random_fn(mock_fill_random);
    im_mock_set_http_ops(&s_http_ops);

    char token[] = "one";
    claw_im_wechat_api_handle_t h = create_api(token);
    token[0] = 'x';

    char *text = im_mock_real_malloc(40004);
    TEST_ASSERT_NOT_NULL(text);
    memset(text, 'x', 40003);
    memcpy(text + 3999, "\xe4\xb8\xad", 3);
    text[40003] = 0;

    reset_state();
    s_expected_context = "context-one";
    TEST_ASSERT_EQUAL(ESP_OK, send_text(h, text));
    TEST_ASSERT_EQUAL(40003, atomic_load(&s_text_bytes));
    TEST_ASSERT_EQUAL_MEMORY(text, s_collected, 40003);
    TEST_ASSERT_EQUAL(11, atomic_load(&s_sends));

    reset_state();
    atomic_store(&s_mode, SPLIT_FAIL);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, send_text(h, text));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_sends));

    for (int m = BAD_CODE; m <= BAD_JSON; m++) {
        reset_state();
        atomic_store(&s_mode, m);
        TEST_ASSERT_NOT_EQUAL(ESP_OK, send_text(h, "hello"));
        TEST_ASSERT_EQUAL(1, atomic_load(&s_sends));
    }

    reset_state();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, send_text(h, "bad\xc0\x80"));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_calls));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, send_text(h, ""));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_calls));
    s_expected_context = "bad\xff";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, send_text(h, "hi"));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_calls));
    s_expected_context = NULL;

    reset_state();
    atomic_store(&s_mode, CANCEL_REPLY);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, send_text(h, "hi"));
    TEST_ASSERT_EQUAL(1, atomic_load(&s_sends));

    reset_state();
    char *long_text = im_mock_real_malloc(65001);
    TEST_ASSERT_NOT_NULL(long_text);
    memset(long_text, 'z', 65000);
    long_text[65000] = 0;
    s_response_delay = 10000000;
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, send_text(h, long_text));
    TEST_ASSERT_EQUAL(12, atomic_load(&s_sends));
    im_mock_real_free(long_text);

    reset_state();
    const claw_im_gateway_control_t expired = {.deadline_us = s_now - 1};
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_wechat_api_send_text(h, &(claw_im_gateway_message_t) {
        .chat_id = "chat",
        .message = "hello",
        .control = &expired,
    }, NULL));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_calls));

    bool complete = false;
    for (int point = 0; point < 160; point++) {
        reset_state();
        im_mock_alloc_start_budget(point);
        esp_err_t err = send_text(h, "allocation test");
        im_mock_alloc_set_budget(-1);
        TEST_ASSERT_TRUE(atomic_load(&s_sends) <= 1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            complete = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(complete);

    char path[256];
    snprintf(path, sizeof(path), "%s/image.bin", root_dir);
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(17, fwrite("seventeen bytes!!", 1, 17, f));
    fclose(f);

    claw_im_gateway_media_t media = {
        .chat_id = "chat",
        .path = path,
        .caption = "caption",
        .control = &s_control,
    };
    reset_state();
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_api_send_image(h, &media, NULL));
    TEST_ASSERT_EQUAL(1, atomic_load(&s_negotiations));
    TEST_ASSERT_EQUAL(1, atomic_load(&s_uploads));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_sends));
    TEST_ASSERT_TRUE(s_history[0] == 2 && s_history[1] == 1);

    for (int m = UPLOAD_FAIL; m <= BAD_UPLOAD_URL; m++) {
        reset_state();
        atomic_store(&s_mode, m);
        TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_wechat_api_send_image(h, &media, NULL));
        TEST_ASSERT_TRUE(atomic_load(&s_sends) < 2);
    }

    complete = false;
    for (int point = 0; point < 320; point++) {
        reset_state();
        im_mock_alloc_start_budget(point);
        esp_err_t err = claw_im_wechat_api_send_image(h, &media, NULL);
        im_mock_alloc_set_budget(-1);
        TEST_ASSERT_TRUE(atomic_load(&s_negotiations) <= 1 &&
                         atomic_load(&s_uploads) <= 1 &&
                         atomic_load(&s_sends) <= 2);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            complete = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(complete);

    reset_state();
    claw_im_wechat_api_handle_t second = create_api("two");
    im_mock_task_t worker;
    im_mock_task_start(&worker, poll_concurrently_task, second);
    for (int i = 0; i < 8; i++) {
        TEST_ASSERT_EQUAL(ESP_OK, send_text(h, "hi"));
    }
    im_mock_task_join(&worker);
    TEST_ASSERT_EQUAL(8, atomic_load(&s_polls));
    TEST_ASSERT_EQUAL(8, atomic_load(&s_sends));
    claw_im_wechat_api_delete(second);

    reset_state();
    cJSON *result = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_api_poll(h, "", 55001, NULL, &result));
    TEST_ASSERT_TRUE(!atomic_load(&s_calls) && !result);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_api_poll(h, "cursor", 1000, NULL, &result));
    cJSON_Delete(result);

    reset_state();
    atomic_store(&s_mode, LARGE_ID_REPLY);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_api_poll(h, "cursor", 1000, NULL, &result));
    const char *ids[] = {"9007199254740992", "9007199254740993", "18446744073709551615"};
    for (unsigned i = 0; i < sizeof(ids) / sizeof(*ids); i++) {
        cJSON *msg = cJSON_GetArrayItem(cJSON_GetObjectItem(result, "msgs"), (int)i);
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(msg, "message_id"));
        TEST_ASSERT_NOT_NULL(id);
        TEST_ASSERT_EQUAL_STRING(ids[i], id);
    }
    cJSON_Delete(result);

    claw_im_wechat_api_handle_t invalid = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_api_create(&(claw_im_wechat_api_config_t) {
        .token = "one\r\n",
    }, &invalid));
    TEST_ASSERT_NULL(invalid);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_api_create(&(claw_im_wechat_api_config_t) {
        .base_url = "http://api.test",
    }, &invalid));
    TEST_ASSERT_NULL(invalid);

    invalid = create_api("");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, send_text(invalid, "hi"));
    claw_im_wechat_api_delete(invalid);
    claw_im_wechat_api_delete(h);
    im_mock_real_free(text);
    TEST_ASSERT_EQUAL(0, atomic_load(&s_active));
}
