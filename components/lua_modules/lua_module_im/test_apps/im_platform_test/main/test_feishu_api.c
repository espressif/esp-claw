/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cJSON.h"
#include "claw_test_runner.h"
#include "feishu_api.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "im_platform_mock.h"
#include "unity.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FEISHU_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)

static const char *s_data_root;
static atomic_uint s_random_seq = 1;

enum {
    GOOD,
    BAD_CODE,
    BAD_ID,
    BAD_STATUS,
    BAD_TOKEN,
    BAD_TTL,
    OVER_BODY,
    CANCEL_BODY,
    SPLIT_FAIL,
    BAD_UPLOAD,
    INCOMPLETE
};

static atomic_int s_mode;
static atomic_int s_active_http;
static atomic_int s_tokens;
static atomic_int s_sends;
static atomic_int s_uploads;
static atomic_int s_sent_bytes;
static atomic_int s_cards;
static atomic_bool s_cancelled;
static atomic_bool s_block_token;
static atomic_bool s_token_entered;
static size_t s_upload_size = 200003;

static const char *feishu_err_name(esp_err_t err)
{
    (void)err;
    return "host-error";
}

static int64_t feishu_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static uint32_t feishu_random(void)
{
    return atomic_fetch_add(&s_random_seq, 1);
}

static bool feishu_stop(void *ctx)
{
    return atomic_load((atomic_bool *)ctx);
}

typedef struct {
    esp_http_client_config_t config;
    const char *post;
    const char *answer;
    char auth[64];
    int mode;
    int declared;
    int written;
    bool closed;
    bool complete;
    char *bytes;
    size_t offset;
} feishu_http_t;

static bool is_token_url(const feishu_http_t *c)
{
    return strstr(c->config.url, "/tenant_access_token/") != NULL;
}

static bool is_endpoint_url(const feishu_http_t *c)
{
    return strstr(c->config.url, "/ws/endpoint") != NULL;
}

static bool is_resource_url(const feishu_http_t *c)
{
    return strstr(c->config.url, "/resources/") != NULL;
}

static esp_http_client_handle_t feishu_http_init(const esp_http_client_config_t *config)
{
    TEST_ASSERT_TRUE(config->disable_auto_redirect && config->crt_bundle_attach &&
                     config->timeout_ms > 0 && config->timeout_ms <= 2000);
    feishu_http_t *c = im_mock_real_malloc(sizeof(*c));
    TEST_ASSERT_NOT_NULL(c);
    memset(c, 0, sizeof(*c));
    c->config = *config;
    c->mode = atomic_load(&s_mode);
    if (is_token_url(c) && c->mode != BAD_TTL) {
        c->mode = GOOD;
    }
    atomic_fetch_add(&s_active_http, 1);
    return (esp_http_client_handle_t)c;
}

static esp_err_t feishu_http_cleanup(esp_http_client_handle_t handle)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    im_mock_real_free(c->bytes);
    im_mock_real_free(c);
    atomic_fetch_sub(&s_active_http, 1);
    return ESP_OK;
}

static esp_err_t feishu_http_close(esp_http_client_handle_t handle)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    if (!c->closed) {
        esp_http_client_event_t e = {
            .client = handle,
            .user_data = c->config.user_data,
            .event_id = HTTP_EVENT_DISCONNECTED,
        };
        TEST_ASSERT_EQUAL(ESP_OK, c->config.event_handler(&e));
        c->closed = true;
    }
    return ESP_OK;
}

static esp_err_t feishu_http_set_header(esp_http_client_handle_t handle, const char *key, const char *value)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    if (!strcmp(key, "Authorization")) {
        TEST_ASSERT_TRUE(strlen(value) < sizeof(c->auth));
        strcpy(c->auth, value);
    } else {
        TEST_ASSERT_EQUAL_STRING("Content-Type", key);
    }
    return ESP_OK;
}

static esp_err_t feishu_http_set_post_field(esp_http_client_handle_t handle, const char *body, int size)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    TEST_ASSERT_EQUAL(strlen(body), (size_t)size);
    c->post = body;
    return ESP_OK;
}

static void feishu_http_emit(feishu_http_t *c, const void *data, size_t size)
{
    esp_http_client_event_t e = {
        .client = (esp_http_client_handle_t)c,
        .user_data = c->config.user_data,
        .event_id = HTTP_EVENT_ON_DATA,
        .data = (void *)data,
        .data_len = (int)size,
    };
    (void)c->config.event_handler(&e);
}

static esp_err_t feishu_http_perform(esp_http_client_handle_t handle)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    int saved_budget = im_mock_alloc_set_budget(-1);
    bool saved_track = im_mock_alloc_set_track_largest(false);
    cJSON *json = c->post ? cJSON_Parse(c->post) : NULL;
    const char *answer = NULL;
    if (is_token_url(c)) {
        TEST_ASSERT_TRUE(json && !c->auth[0]);
        atomic_fetch_add(&s_tokens, 1);
        atomic_store(&s_token_entered, true);
        while (atomic_load(&s_block_token)) {
            FEISHU_DELAY_MS(1);
        }
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(json, "app_id"));
        TEST_ASSERT_NOT_NULL(id);
        answer = c->mode == BAD_TTL ? "{\"code\":0,\"tenant_access_token\":\"token\",\"expire\":1.5}" :
                 (!strcmp(id, "one") ? "{\"code\":0,\"tenant_access_token\":\"one\",\"expire\":7200}" :
                  "{\"code\":0,\"tenant_access_token\":\"two\",\"expire\":7200}");
    } else if (is_endpoint_url(c)) {
        TEST_ASSERT_TRUE(json && cJSON_GetObjectItem(json, "AppID") &&
                         cJSON_GetObjectItem(json, "AppSecret") && !c->auth[0]);
        answer = "{\"code\":0,\"data\":{\"URL\":\"wss://feishu.test/?service_id=42\","
                 "\"ClientConfig\":{\"PingInterval\":1,\"ReconnectInterval\":1,\"ReconnectNonce\":0}}}";
    } else if (is_resource_url(c)) {
        TEST_ASSERT_TRUE(c->auth[0] != '\0');
#ifndef FEISHU_BACKEND_TEST
        TEST_ASSERT_NOT_NULL(strstr(c->config.url, "/a%2Fb/resources/key%3Fx?type=image"));
#endif
        esp_http_client_event_t e = {
            .client = handle,
            .user_data = c->config.user_data,
            .event_id = HTTP_EVENT_ON_HEADER,
            .header_key = "Content-Type",
            .header_value = " image/png ; charset=binary",
        };
        TEST_ASSERT_EQUAL(ESP_OK, c->config.event_handler(&e));
        answer = "fake png bytes";
    } else {
        TEST_ASSERT_TRUE(json && (!strcmp(c->auth, "Bearer one") || !strcmp(c->auth, "Bearer two")));
        const char *kind = cJSON_GetStringValue(cJSON_GetObjectItem(json, "msg_type"));
        TEST_ASSERT_NOT_NULL(kind);
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(json, "content"));
        TEST_ASSERT_NOT_NULL(text);
        cJSON *content = cJSON_Parse(text);
        TEST_ASSERT_NOT_NULL(content);
        const char *chat = cJSON_GetStringValue(cJSON_GetObjectItem(json, "receive_id"));
        if (!strcmp(chat, "oc_two")) {
            TEST_ASSERT_EQUAL_STRING("Bearer two", c->auth);
        }
        int count = atomic_fetch_add(&s_sends, 1) + 1;
        if (!strcmp(kind, "text")) {
            const char *part = cJSON_GetStringValue(cJSON_GetObjectItem(content, "text"));
            TEST_ASSERT_TRUE(part && strlen(part) <= 1800);
            atomic_fetch_add(&s_sent_bytes, (int)strlen(part));
        } else if (!strcmp(kind, "interactive")) {
            cJSON *elements = cJSON_GetObjectItem(cJSON_GetObjectItem(content, "body"), "elements");
            if (cJSON_GetArraySize(elements) > 1) {
                TEST_ASSERT_EQUAL(3, cJSON_GetArraySize(elements));
                for (int i = 1; i <= 2; ++i) {
                    cJSON *actions = cJSON_GetObjectItem(cJSON_GetArrayItem(elements, i), "behaviors");
                    cJSON *value = cJSON_GetObjectItem(cJSON_GetArrayItem(actions, 0), "value");
                    TEST_ASSERT_EQUAL_STRING(i == 1 ? "claw:y:00000001ffffffff" : "claw:n:00000001ffffffff",
                                             cJSON_GetStringValue(cJSON_GetObjectItem(value, "approval")));
                }
            }
            atomic_fetch_add(&s_cards, 1);
        } else {
            TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(content, !strcmp(kind, "image") ? "image_key" : "file_key"));
        }
        cJSON_Delete(content);
        answer = c->mode == BAD_CODE || (c->mode == SPLIT_FAIL && count == 2) ? "{\"code\":1}" :
                 c->mode == BAD_TOKEN ? "{\"code\":99991663}" :
                 c->mode == BAD_ID ? "{\"code\":0,\"data\":{\"message_id\":null}}" :
                 "{\"code\":0,\"data\":{\"message_id\":\"sent\"}}";
    }
    cJSON_Delete(json);
    im_mock_alloc_set_track_largest(saved_track);
    im_mock_alloc_set_budget(saved_budget);

    if (c->mode == OVER_BODY) {
        char *part = im_mock_real_malloc(4096);
        TEST_ASSERT_NOT_NULL(part);
        memset(part, 'x', 4096);
        for (int i = 0; i < 40 && !c->closed; i++) {
            feishu_http_emit(c, part, 4096);
        }
        im_mock_real_free(part);
        TEST_ASSERT_TRUE(c->closed);
        return ESP_OK;
    }
    if (c->mode == CANCEL_BODY) {
        feishu_http_emit(c, answer, 1);
        atomic_store(&s_cancelled, true);
        feishu_http_emit(c, answer + 1, strlen(answer) - 1);
        TEST_ASSERT_TRUE(c->closed);
    } else {
        feishu_http_emit(c, answer, strlen(answer));
    }
    c->complete = c->mode != INCOMPLETE;
    return ESP_OK;
}

static int feishu_http_get_status_code(esp_http_client_handle_t handle)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    return c->mode == BAD_STATUS ? 500 : (c->mode == BAD_TOKEN ? 400 : 200);
}

static bool feishu_http_is_complete(esp_http_client_handle_t handle)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    return c->complete;
}

static esp_err_t feishu_http_open(esp_http_client_handle_t handle, int size)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    TEST_ASSERT_TRUE(c->auth[0] && (strstr(c->config.url, "/files") || strstr(c->config.url, "/images")));
    c->declared = size;
    c->bytes = im_mock_real_malloc((size_t)size + 1);
    TEST_ASSERT_NOT_NULL(c->bytes);
    memset(c->bytes, 0, (size_t)size + 1);
    atomic_fetch_add(&s_uploads, 1);
    return ESP_OK;
}

static int feishu_http_write(esp_http_client_handle_t handle, const char *data, int size)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    int n = size > 137 ? 137 : size;
    TEST_ASSERT_TRUE(c->written + n <= c->declared);
    memcpy(c->bytes + c->written, data, (size_t)n);
    c->written += n;
    if (c->mode == CANCEL_BODY) {
        atomic_store(&s_cancelled, true);
    }
    return n;
}

static int64_t feishu_http_fetch_headers(esp_http_client_handle_t handle)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    TEST_ASSERT_EQUAL(c->declared, c->written);
    const char *start = strstr(c->bytes, "filename=\"");
    TEST_ASSERT_NOT_NULL(start);
    start = strstr(start, "\r\n\r\n");
    TEST_ASSERT_NOT_NULL(start);
    start += 4;
    TEST_ASSERT_TRUE(start + s_upload_size < c->bytes + c->written);
    for (size_t i = 0; i < s_upload_size; i++) {
        TEST_ASSERT_EQUAL(i % 251, (unsigned char)start[i]);
    }
    TEST_ASSERT_EQUAL_MEMORY("\r\n------claw-feishu-", start + s_upload_size, 20);
    c->answer = c->mode == BAD_UPLOAD ? "{\"code\":1}" :
                (strstr(c->config.url, "/images") ?
                 "{\"code\":0,\"data\":{\"image_key\":\"img-key\"}}" :
                 "{\"code\":0,\"data\":{\"file_key\":\"file-key\"}}");
    return (int64_t)strlen(c->answer);
}

static int feishu_http_read(esp_http_client_handle_t handle, char *buffer, int size)
{
    feishu_http_t *c = (feishu_http_t *)handle;
    size_t n = strlen(c->answer) - c->offset;
    if (n > (size_t)size) {
        n = (size_t)size;
    }
    if (n > 5) {
        n = 5;
    }
    memcpy(buffer, c->answer + c->offset, n);
    feishu_http_emit(c, c->answer + c->offset, n);
    c->offset += n;
    if (c->offset == strlen(c->answer)) {
        c->complete = true;
    }
    return (int)n;
}

static const im_http_mock_ops_t s_feishu_http_ops = {
    .init = feishu_http_init,
    .cleanup = feishu_http_cleanup,
    .close = feishu_http_close,
    .set_header = feishu_http_set_header,
    .set_post_field = feishu_http_set_post_field,
    .perform = feishu_http_perform,
    .get_status_code = feishu_http_get_status_code,
    .open = feishu_http_open,
    .write = feishu_http_write,
    .fetch_headers = feishu_http_fetch_headers,
    .read = feishu_http_read,
    .is_complete = feishu_http_is_complete,
};

static void reset_feishu_api_state(int m)
{
    TEST_ASSERT_EQUAL(0, atomic_load(&s_active_http));
    atomic_store(&s_mode, m);
    atomic_store(&s_cancelled, false);
    atomic_store(&s_sends, 0);
    atomic_store(&s_sent_bytes, 0);
    atomic_store(&s_cards, 0);
    atomic_store(&s_uploads, 0);
}

#ifndef FEISHU_BACKEND_TEST
static claw_im_feishu_api_handle_t create_feishu_api(const char *id)
{
    claw_im_feishu_api_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_create(&(claw_im_feishu_api_config_t) {
        .app_id = id,
        .app_secret = "secret",
        .stop_requested = feishu_stop,
        .stop_ctx = &s_cancelled,
    }, &h));
    return h;
}

static void concurrent_send_task(void *ctx)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(ctx, &(claw_im_gateway_message_t) {
        .chat_id = "ou_one",
        .message = "hello",
    }));
}

TEST_CASE("feishu REST API tokens, bounded sends, uploads, downloads and OOM", "[im_platform][feishu_api]")
{
    s_data_root = claw_test_runner_root();
    atomic_store(&s_random_seq, 1);
    atomic_store(&s_active_http, 0);
    atomic_store(&s_tokens, 0);
    atomic_store(&s_block_token, false);
    atomic_store(&s_token_entered, false);
    reset_feishu_api_state(GOOD);

    im_mock_set_paths_root(s_data_root);
    im_mock_set_err_name_fn(feishu_err_name);
    im_mock_set_time_fn(feishu_time);
    im_mock_set_random_fn(feishu_random);
    im_mock_set_http_ops(&s_feishu_http_ops);

    claw_im_feishu_api_handle_t h = create_feishu_api("one");
    claw_im_gateway_message_t message = {.chat_id = "ou_one", .message = "hello"};
    atomic_store(&s_block_token, true);
    im_mock_task_t workers[8];
    for (int i = 0; i < 8; i++) {
        im_mock_task_start(&workers[i], concurrent_send_task, h);
    }
    for (int i = 0; i < 2000 && !atomic_load(&s_token_entered); i++) {
        FEISHU_DELAY_MS(1);
    }
    TEST_ASSERT_TRUE(atomic_load(&s_token_entered));
    FEISHU_DELAY_MS(20);
    TEST_ASSERT_EQUAL(1, atomic_load(&s_tokens));
    atomic_store(&s_block_token, false);
    for (int i = 0; i < 8; i++) {
        im_mock_task_join(&workers[i]);
    }
    TEST_ASSERT_EQUAL(1, atomic_load(&s_tokens));
    TEST_ASSERT_EQUAL(8, atomic_load(&s_sends));

    cJSON *endpoint = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_get_endpoint(h, NULL, &endpoint));
    cJSON_Delete(endpoint);

    reset_feishu_api_state(BAD_CODE);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(h, &message));
    TEST_ASSERT_TRUE(atomic_load(&s_sends) == 1 && atomic_load(&s_cards) == 1); /* No uncertain-response fallback. */

    const int errors[] = {BAD_ID, BAD_STATUS, OVER_BODY, CANCEL_BODY, INCOMPLETE};
    for (size_t i = 0; i < sizeof(errors) / sizeof(*errors); i++) {
        reset_feishu_api_state(errors[i]);
        TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(h, &message));
        TEST_ASSERT_EQUAL(0, atomic_load(&s_active_http));
    }

    reset_feishu_api_state(BAD_TOKEN);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(h, &message));
    int count = atomic_load(&s_tokens);
    reset_feishu_api_state(GOOD);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(h, &message));
    TEST_ASSERT_EQUAL(count + 1, atomic_load(&s_tokens));

    claw_im_gateway_message_t approval = message;
    approval.approval_session = 1;
    approval.approval_request = UINT32_MAX;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(h, &approval));

    char *long_text = im_mock_real_malloc(40001);
    TEST_ASSERT_NOT_NULL(long_text);
    memset(long_text, 'a', 40000);
    long_text[40000] = 0;
    message.message = long_text;
    reset_feishu_api_state(GOOD);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(h, &message));
    TEST_ASSERT_TRUE(!atomic_load(&s_cards) && atomic_load(&s_sent_bytes) == 40000);
    reset_feishu_api_state(SPLIT_FAIL);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(h, &message));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_sends));
    im_mock_real_free(long_text);
    message.message = "hello";

    bool reached_success = false;
    for (int budget = 0; budget < 180; budget++) {
        reset_feishu_api_state(GOOD);
        im_mock_alloc_start_budget(budget);
        esp_err_t err = claw_im_feishu_api_send_message(h, &message);
        im_mock_alloc_set_budget(-1);
        TEST_ASSERT_EQUAL(0, atomic_load(&s_active_http));
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            reached_success = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(reached_success);

    char path[256];
    snprintf(path, sizeof(path), "%s/upload.bin", s_data_root);
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    for (size_t i = 0; i < s_upload_size; i++) {
        TEST_ASSERT_NOT_EQUAL(EOF, fputc((int)(i % 251), f));
    }
    TEST_ASSERT_EQUAL(0, fclose(f));

    claw_im_gateway_media_t media = {.chat_id = "ou_one", .path = path, .caption = "caption"};
    reset_feishu_api_state(GOOD);
    im_mock_alloc_reset();
    im_mock_alloc_set_track_largest(true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_send_file(h, &media));
    im_mock_alloc_set_track_largest(false);
    TEST_ASSERT_TRUE(im_mock_alloc_largest() < 65536 &&
                     atomic_load(&s_uploads) == 1 &&
                     atomic_load(&s_sends) == 2);

    reached_success = false;
    media.caption = NULL;
    for (int budget = 0; budget < 220; budget++) {
        reset_feishu_api_state(GOOD);
        im_mock_alloc_start_budget(budget);
        esp_err_t err = claw_im_feishu_api_send_file(h, &media);
        im_mock_alloc_set_budget(-1);
        TEST_ASSERT_EQUAL(0, atomic_load(&s_active_http));
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            reached_success = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(reached_success);

    reset_feishu_api_state(BAD_UPLOAD);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_feishu_api_send_image(h, &media));
    TEST_ASSERT_TRUE(atomic_load(&s_uploads) == 1 && !atomic_load(&s_sends));

    reset_feishu_api_state(CANCEL_BODY);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_feishu_api_send_file(h, &media));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_sends));

    reset_feishu_api_state(GOOD);
    char downloaded[256];
    snprintf(downloaded, sizeof(downloaded), "%s/image.bin", s_data_root);
    claw_im_attachment_download_result_t result;
    claw_im_feishu_resource_config_t resource = {
        .message_id = "a/b",
        .resource_key = "key?x",
        .kind = "image",
        .path = downloaded,
        .max_bytes = 1024,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_download(h, &resource, &result));
    TEST_ASSERT_EQUAL(14, result.size_bytes);
    TEST_ASSERT_EQUAL_STRING("image/png", result.mime);
    f = fopen(downloaded, "rb");
    TEST_ASSERT_NOT_NULL(f);
    char bytes[20] = {0};
    TEST_ASSERT_EQUAL(14, fread(bytes, 1, sizeof(bytes), f));
    fclose(f);
    TEST_ASSERT_EQUAL_STRING("fake png bytes", bytes);

    reset_feishu_api_state(CANCEL_BODY);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_feishu_api_download(h, &resource, &result));
    TEST_ASSERT_TRUE(!result.size_bytes && !result.mime[0]);
    f = fopen(downloaded, "rb");
    TEST_ASSERT_NOT_NULL(f);
    memset(bytes, 0, sizeof(bytes));
    TEST_ASSERT_EQUAL(14, fread(bytes, 1, sizeof(bytes), f));
    fclose(f);
    TEST_ASSERT_EQUAL_STRING("fake png bytes", bytes);

    reset_feishu_api_state(GOOD);
    claw_im_feishu_api_handle_t second = create_feishu_api("two");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(second, &(claw_im_gateway_message_t) {
        .chat_id = "oc_two",
        .message = "hi",
    }));
    claw_im_feishu_api_delete(h);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(second, &(claw_im_gateway_message_t) {
        .chat_id = "oc_two",
        .message = "still works",
    }));
    claw_im_feishu_api_delete(second);

    reset_feishu_api_state(BAD_TTL);
    h = create_feishu_api("one");
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_feishu_api_send_message(h, &message));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_sends));
    claw_im_feishu_api_delete(h);
    TEST_ASSERT_EQUAL(0, atomic_load(&s_active_http));
}
#endif
