/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Production QQ workers/Gateway/protocol, with independent SDK tasks and real base64/file checks. */
#include "cJSON.h"
#include "claw_im_qq.h"
#include "claw_json.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "im_platform_mock.h"
#include "mbedtls/base64.h"
#include "unity.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define QQ_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)

static const char *s_data_root;
static atomic_uint s_random_seq = 1;
static atomic_int s_create_count;
static atomic_int s_fail_create;

enum {
    GOOD,
    BAD_OK,
    BAD_ID,
    BAD_STATUS,
    INVALID_TOKEN,
    OVER_BODY,
    CANCEL_BODY,
    BLOCK_BODY,
    SPLIT_FAIL
};

static atomic_int s_mode;
static atomic_int s_active_http;
static atomic_int s_sends;
static atomic_int s_tokens;
static atomic_int s_uploads;
static atomic_int s_close_count;
static atomic_int s_active_ws;
static atomic_int s_ws_created;
static atomic_int s_ws_destroyed;
static atomic_int s_identified;
static atomic_int s_heartbeats;
static atomic_int s_feed;
static atomic_int s_text_events;
static atomic_int s_media_events;
static atomic_int s_sent_bytes;
static atomic_bool s_cancelled;
static atomic_bool s_send_entered;
static atomic_bool s_release_send;
static atomic_bool s_block_destroy;
static atomic_bool s_destroy_entered;
static atomic_bool s_fail_ws_start;
static atomic_bool s_block_token;
static atomic_bool s_token_entered;
static claw_im_qq_handle_t s_current;
static char s_paths[2][256];
static size_t s_upload_size = 200003;
static char s_long_id[118];
static char s_last_id[CLAW_IM_CHAT_BYTES];
static atomic_bool s_online;

static const char *qq_err_name(esp_err_t err)
{
    (void)err;
    return "host-error";
}

static int64_t qq_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static uint32_t qq_random(void)
{
    return atomic_fetch_add(&s_random_seq, 1);
}

static bool qq_task_gate(const claw_task_config_t *config, TaskHandle_t *out)
{
    TEST_ASSERT_TRUE(!out && config->stack_size >= 6144);
    if (atomic_fetch_add(&s_create_count, 1) + 1 == atomic_load(&s_fail_create)) {
        return false;
    }
    return true;
}

static bool qq_cancel(void *ctx)
{
    (void)ctx;
    return atomic_load(&s_cancelled);
}

static bool qq_network_online(void *ctx)
{
    (void)ctx;
    return atomic_load(&s_online);
}

static void wait_count(atomic_int *n, int value)
{
    for (int i = 0; i < 6000 && atomic_load(n) < value; ++i) {
        QQ_DELAY_MS(1);
    }
    TEST_ASSERT_TRUE(atomic_load(n) >= value);
}

static void wait_flag(atomic_bool *flag)
{
    for (int i = 0; i < 6000 && !atomic_load(flag); ++i) {
        QQ_DELAY_MS(1);
    }
    TEST_ASSERT_TRUE(atomic_load(flag));
}

static void reset_mode(int value)
{
    atomic_store(&s_mode, value);
    atomic_store(&s_sends, 0);
    atomic_store(&s_sent_bytes, 0);
    atomic_store(&s_cancelled, false);
}

typedef struct {
    esp_http_client_config_t config;
    const char *post;
    char auth[64];
    bool complete;
    bool closed;
    bool stream;
    int mode;
    int declared;
    int written;
    char *bytes;
    const char *answer;
    size_t offset;
} qq_http_t;

static bool is_token_url(const qq_http_t *c)
{
    return strstr(c->config.url, "getAppAccessToken") != NULL;
}

static bool is_gateway_url(const qq_http_t *c)
{
    return strstr(c->config.url, "/gateway") != NULL;
}

static bool is_cdn_url(const qq_http_t *c)
{
    return strstr(c->config.url, "https://cdn/") != NULL;
}

static esp_http_client_handle_t qq_http_init(const esp_http_client_config_t *config)
{
    TEST_ASSERT_TRUE(config->disable_auto_redirect && config->crt_bundle_attach &&
                     config->timeout_ms > 0 && config->timeout_ms <= 2000);
    qq_http_t *c = im_mock_real_malloc(sizeof(*c));
    TEST_ASSERT_NOT_NULL(c);
    memset(c, 0, sizeof(*c));
    c->config = *config;
    c->mode = is_token_url(c) || is_gateway_url(c) || is_cdn_url(c) ? GOOD : atomic_load(&s_mode);
    atomic_fetch_add(&s_active_http, 1);
    return (esp_http_client_handle_t)c;
}

static esp_err_t qq_http_cleanup(esp_http_client_handle_t handle)
{
    qq_http_t *c = (qq_http_t *)handle;
    im_mock_real_free(c->bytes);
    im_mock_real_free(c);
    atomic_fetch_sub(&s_active_http, 1);
    return ESP_OK;
}

static esp_err_t qq_http_close(esp_http_client_handle_t handle)
{
    qq_http_t *c = (qq_http_t *)handle;
    if (!c->closed) {
        esp_http_client_event_t e = {
            .client = handle,
            .user_data = c->config.user_data,
            .event_id = HTTP_EVENT_DISCONNECTED,
        };
        TEST_ASSERT_EQUAL(ESP_OK, c->config.event_handler(&e));
        c->closed = true;
        atomic_fetch_add(&s_close_count, 1);
    }
    return ESP_OK;
}

static esp_err_t qq_http_set_header(esp_http_client_handle_t handle, const char *key, const char *value)
{
    qq_http_t *c = (qq_http_t *)handle;
    if (!strcmp(key, "Authorization")) {
        TEST_ASSERT_TRUE(strlen(value) < sizeof(c->auth));
        strcpy(c->auth, value);
    } else {
        TEST_ASSERT_EQUAL_STRING("Content-Type", key);
    }
    return ESP_OK;
}

static esp_err_t qq_http_set_post_field(esp_http_client_handle_t handle, const char *body, int size)
{
    qq_http_t *c = (qq_http_t *)handle;
    TEST_ASSERT_EQUAL(strlen(body), (size_t)size);
    c->post = body;
    return ESP_OK;
}

static void qq_http_emit(qq_http_t *c, const char *body, size_t size)
{
    esp_http_client_event_t e = {
        .client = (esp_http_client_handle_t)c,
        .user_data = c->config.user_data,
        .event_id = HTTP_EVENT_ON_DATA,
        .data = (void *)body,
        .data_len = (int)size,
    };
    (void)c->config.event_handler(&e);
}

static esp_err_t qq_http_perform(esp_http_client_handle_t handle)
{
    qq_http_t *c = (qq_http_t *)handle;
    int saved_budget = im_mock_alloc_set_budget(-1);
    bool saved_track = im_mock_alloc_set_track_largest(false);
    const char *body = NULL;
    cJSON *json = c->post ? cJSON_Parse(c->post) : NULL;
    if (is_token_url(c)) {
        TEST_ASSERT_NOT_NULL(json);
        atomic_fetch_add(&s_tokens, 1);
        atomic_store(&s_token_entered, true);
        while (atomic_load(&s_block_token)) {
            QQ_DELAY_MS(1);
        }
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(json, "appId"));
        TEST_ASSERT_NOT_NULL(id);
        body = !strcmp(id, "one") ?
               "{\"access_token\":\"token-one\",\"expires_in\":\"7200\"}" :
               "{\"access_token\":\"token-two\",\"expires_in\":7200}";
    } else if (is_gateway_url(c)) {
        TEST_ASSERT_TRUE(!c->post && c->auth[0]);
        body = !strcmp(c->auth, "QQBot token-one") ?
               "{\"url\":\"wss://qq.test/one\"}" : "{\"url\":\"wss://qq.test/two\"}";
    } else if (is_cdn_url(c)) {
        body = strstr(c->config.url, "first") ? "first-file" : "second-file";
    } else {
        TEST_ASSERT_TRUE(json && c->auth[0]);
        int count = atomic_fetch_add(&s_sends, 1) + 1;
        cJSON *type = cJSON_GetObjectItem(json, "msg_type");
        TEST_ASSERT_TRUE(cJSON_IsNumber(type));
        if (type->valueint == 7) {
            TEST_ASSERT_EQUAL_STRING("file-token", cJSON_GetStringValue(cJSON_GetObjectItem(
                                                                            cJSON_GetObjectItem(json, "media"), "file_info")));
        } else {
            cJSON *target = type->valueint == 2 ? cJSON_GetObjectItem(json, "markdown") : json;
            const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(target, "content"));
            TEST_ASSERT_TRUE(text && strlen(text) <= 1500);
            atomic_fetch_add(&s_sent_bytes, (int)strlen(text));
        }
        if (c->mode == BLOCK_BODY) {
            atomic_store(&s_send_entered, true);
            while (!atomic_load(&s_release_send)) {
                QQ_DELAY_MS(1);
            }
        }
        body = (c->mode == BAD_OK || (c->mode == SPLIT_FAIL && count == 2)) ? "{\"code\":9000}" :
               c->mode == BAD_ID ? "{\"id\":null}" :
               c->mode == INVALID_TOKEN ? "{\"code\":11244}" : "{\"id\":\"sent-id\"}";
    }
    cJSON_Delete(json);
    im_mock_alloc_set_track_largest(saved_track);
    im_mock_alloc_set_budget(saved_budget);

    if (c->mode == OVER_BODY) {
        char *part = im_mock_real_malloc(4096);
        TEST_ASSERT_NOT_NULL(part);
        memset(part, 'x', 4096);
        for (int i = 0; i < 40 && !c->closed; ++i) {
            qq_http_emit(c, part, 4096);
        }
        im_mock_real_free(part);
        TEST_ASSERT_TRUE(c->closed);
        return ESP_OK;
    }
    if (c->mode == CANCEL_BODY) {
        qq_http_emit(c, body, 1);
        atomic_store(&s_cancelled, true);
        qq_http_emit(c, body + 1, strlen(body) - 1);
        TEST_ASSERT_TRUE(c->closed);
    } else {
        qq_http_emit(c, body, strlen(body));
    }
    c->complete = true;
    return ESP_OK;
}

static int qq_http_get_status_code(esp_http_client_handle_t handle)
{
    qq_http_t *c = (qq_http_t *)handle;
    return c->mode == INVALID_TOKEN ? 400 : (c->mode == BAD_STATUS ? 500 : 200);
}

static bool qq_http_is_complete(esp_http_client_handle_t handle)
{
    qq_http_t *c = (qq_http_t *)handle;
    return c->complete;
}

static esp_err_t qq_http_open(esp_http_client_handle_t handle, int size)
{
    qq_http_t *c = (qq_http_t *)handle;
    TEST_ASSERT_TRUE(c->auth[0] && strstr(c->config.url, "/files"));
    c->stream = true;
    c->declared = size;
    c->bytes = im_mock_real_malloc((size_t)size + 1);
    TEST_ASSERT_NOT_NULL(c->bytes);
    memset(c->bytes, 0, (size_t)size + 1);
    atomic_fetch_add(&s_uploads, 1);
    return ESP_OK;
}

static int qq_http_write(esp_http_client_handle_t handle, const char *bytes, int size)
{
    qq_http_t *c = (qq_http_t *)handle;
    int n = size > 137 ? 137 : size;
    TEST_ASSERT_TRUE(c->stream && c->written + n <= c->declared);
    memcpy(c->bytes + c->written, bytes, (size_t)n);
    c->written += n;
    if (c->mode == CANCEL_BODY) {
        atomic_store(&s_cancelled, true);
    }
    return n;
}

static int64_t qq_http_fetch_headers(esp_http_client_handle_t handle)
{
    qq_http_t *c = (qq_http_t *)handle;
    TEST_ASSERT_EQUAL(c->declared, c->written);
    int saved_budget = im_mock_alloc_set_budget(-1);
    bool saved_track = im_mock_alloc_set_track_largest(false);
    cJSON *json = cJSON_Parse(c->bytes);
    TEST_ASSERT_NOT_NULL(json);
    const char *encoded = cJSON_GetStringValue(cJSON_GetObjectItem(json, "file_data"));
    TEST_ASSERT_NOT_NULL(encoded);
    unsigned char *raw = im_mock_real_malloc(s_upload_size);
    TEST_ASSERT_NOT_NULL(raw);
    size_t decoded = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_decode(raw, s_upload_size, &decoded,
                                               (const unsigned char *)encoded, strlen(encoded)));
    TEST_ASSERT_EQUAL(s_upload_size, decoded);
    for (size_t i = 0; i < decoded; ++i) {
        TEST_ASSERT_EQUAL((unsigned char)(i % 251), raw[i]);
    }
    im_mock_real_free(raw);
    cJSON_Delete(json);
    im_mock_alloc_set_track_largest(saved_track);
    im_mock_alloc_set_budget(saved_budget);

    c->answer = c->mode == BAD_OK ? "{\"code\":9000}" : "{\"file_info\":\"file-token\"}";
    qq_http_emit(c, c->answer, 4);
    c->offset = 4;
    return (int64_t)strlen(c->answer);
}

static int qq_http_read(esp_http_client_handle_t handle, char *out, int size)
{
    qq_http_t *c = (qq_http_t *)handle;
    int n = (int)(strlen(c->answer) - c->offset);
    if (n > size) {
        n = size;
    }
    memcpy(out, c->answer + c->offset, (size_t)n);
    qq_http_emit(c, out, (size_t)n);
    c->offset += (size_t)n;
    c->complete = c->offset == strlen(c->answer);
    return n;
}

static const im_http_mock_ops_t s_qq_http_ops = {
    .init = qq_http_init,
    .cleanup = qq_http_cleanup,
    .close = qq_http_close,
    .set_header = qq_http_set_header,
    .set_post_field = qq_http_set_post_field,
    .perform = qq_http_perform,
    .get_status_code = qq_http_get_status_code,
    .open = qq_http_open,
    .write = qq_http_write,
    .fetch_headers = qq_http_fetch_headers,
    .read = qq_http_read,
    .is_complete = qq_http_is_complete,
};

typedef struct {
    esp_websocket_client_config_t config;
    TaskHandle_t owner;
    im_mock_task_t task;
    esp_event_handler_t callback;
    void *ctx;
    atomic_bool stop;
    atomic_bool ack;
    bool running;
} qq_ws_t;

static void ws_emit_event(qq_ws_t *c, int32_t id, void *data)
{
    c->callback(c->ctx, WEBSOCKET_EVENTS, id, data);
}

static void ws_chunk(qq_ws_t *c, const char *bytes, int size, int total, int offset, int opcode, bool fin)
{
    esp_websocket_event_data_t e = {
        .client = (esp_websocket_client_handle_t)c,
        .user_context = c->config.user_context,
        .data_ptr = bytes,
        .data_len = size,
        .payload_len = total,
        .payload_offset = offset,
        .op_code = opcode,
        .fin = fin,
    };
    ws_emit_event(c, WEBSOCKET_EVENT_DATA, &e);
}

static void ws_json(qq_ws_t *c, const char *json, bool fragmented)
{
    int n = (int)strlen(json);
    int first = 7;
    if (fragmented) {
        ws_chunk(c, json, first, first, 0, 1, false);
        ws_chunk(c, json + first, 3, n - first, 0, 0, true);
        ws_chunk(c, json + first + 3, n - first - 3, n - first, 3, 0, true);
    } else {
        ws_chunk(c, json, first, n, 0, 1, true);
        ws_chunk(c, json + first, n - first, n, first, 1, true);
    }
}

static void ws_worker_task(void *ptr)
{
    qq_ws_t *c = ptr;
    ws_emit_event(c, WEBSOCKET_EVENT_CONNECTED, NULL);
    ws_json(c, "{\"op\":10,\"d\":{\"heartbeat_interval\":1000}}", true);
    while (!atomic_load(&c->stop)) {
        if (atomic_exchange(&c->ack, false)) {
            ws_json(c, "{\"op\":11,\"d\":null}", false);
        }
        int next = atomic_exchange(&s_feed, 0);
        if (next == 1 || next == 2) {
            const char *text =
                next == 1 ?
                "{\"op\":0,\"s\":1,\"t\":\"C2C_MESSAGE_CREATE\",\"d\":{\"id\":\"first\",\"author\":"
                "{\"user_openid\":\"user\"},\"content\":\"hello\"}}" :
                "{\"op\":0,\"s\":2,\"t\":\"GROUP_AT_MESSAGE_CREATE\",\"d\":{\"id\":\"second\","
                "\"group_openid\":\"group-id\",\"author\":{\"member_openid\":\"member\"},"
                "\"content\":\"files\",\"attachments\":["
                "{\"url\":\"https://cdn/first.txt\",\"filename\":\"first.txt\"},"
                "{\"url\":\"https://cdn/second.txt\",\"filename\":\"second.txt\"}]}}";
            ws_json(c, text, true);
        } else if (next == 3) {
            ws_chunk(c, "x", 1, 65537, 0, 1, true);
        } else if (next == 4) {
            ws_chunk(c, "{", 1, 20, 0, 1, true);
            ws_chunk(c, "}", 1, 20, 5, 1, true);
        } else if (next == 5) {
            char frame[512];
            snprintf(frame, sizeof(frame),
                     "{\"op\":0,\"s\":3,\"t\":\"C2C_MESSAGE_CREATE\",\"d\":{\"id\":\"%s\","
                     "\"author\":{\"user_openid\":\"user\"},\"content\":\"long\"}}",
                     s_long_id);
            ws_json(c, frame, true);
        }
        QQ_DELAY_MS(1);
    }
    ws_emit_event(c, WEBSOCKET_EVENT_DISCONNECTED, NULL);
}

static esp_websocket_client_handle_t qq_ws_init(const esp_websocket_client_config_t *config)
{
    TEST_ASSERT_TRUE(config->network_timeout_ms == 2000 && config->crt_bundle_attach &&
                     config->disable_auto_reconnect);
    qq_ws_t *c = im_mock_real_malloc(sizeof(*c));
    TEST_ASSERT_NOT_NULL(c);
    memset(c, 0, sizeof(*c));
    c->config = *config;
    c->owner = xTaskGetCurrentTaskHandle();
    atomic_init(&c->stop, false);
    atomic_init(&c->ack, false);
    atomic_fetch_add(&s_active_ws, 1);
    atomic_fetch_add(&s_ws_created, 1);
    return (esp_websocket_client_handle_t)c;
}

static esp_err_t qq_ws_register_events(esp_websocket_client_handle_t handle, esp_websocket_event_id_t id,
                                       esp_event_handler_t cb, void *ctx)
{
    qq_ws_t *c = (qq_ws_t *)handle;
    TEST_ASSERT_TRUE(c->owner == xTaskGetCurrentTaskHandle() && id == WEBSOCKET_EVENT_ANY);
    c->callback = cb;
    c->ctx = ctx;
    return ESP_OK;
}

static esp_err_t qq_ws_start(esp_websocket_client_handle_t handle)
{
    qq_ws_t *c = (qq_ws_t *)handle;
    TEST_ASSERT_TRUE(c->owner == xTaskGetCurrentTaskHandle());
    if (atomic_exchange(&s_fail_ws_start, false)) {
        return ESP_FAIL;
    }
    im_mock_task_start(&c->task, ws_worker_task, c);
    c->running = true;
    return ESP_OK;
}

static int qq_ws_send_text(esp_websocket_client_handle_t handle, const char *text, int size, TickType_t wait)
{
    qq_ws_t *c = (qq_ws_t *)handle;
    TEST_ASSERT_TRUE(c->owner == xTaskGetCurrentTaskHandle() && wait <= 1000 && size == (int)strlen(text));
    cJSON *root = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(root);
    int op = cJSON_GetObjectItem(root, "op")->valueint;
    if (op == 2) {
        const char *token = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "d"), "token"));
        TEST_ASSERT_EQUAL_STRING(strstr(c->config.uri, "one") ? "QQBot token-one" : "QQBot token-two", token);
        atomic_fetch_add(&s_identified, 1);
    } else {
        TEST_ASSERT_EQUAL(1, op);
        atomic_fetch_add(&s_heartbeats, 1);
        atomic_store(&c->ack, true);
    }
    cJSON_Delete(root);
    return size;
}

static esp_err_t qq_ws_destroy(esp_websocket_client_handle_t handle)
{
    qq_ws_t *c = (qq_ws_t *)handle;
    TEST_ASSERT_TRUE(c->owner == xTaskGetCurrentTaskHandle());
    atomic_store(&s_destroy_entered, true);
    while (atomic_load(&s_block_destroy)) {
        QQ_DELAY_MS(1);
    }
    atomic_store(&c->stop, true);
    if (c->running) {
        im_mock_task_join(&c->task);
    }
    im_mock_real_free(c);
    atomic_fetch_sub(&s_active_ws, 1);
    atomic_fetch_add(&s_ws_destroyed, 1);
    return ESP_OK;
}

static const im_ws_mock_ops_t s_qq_ws_ops = {
    .init = qq_ws_init,
    .register_events = qq_ws_register_events,
    .start = qq_ws_start,
    .send_text = qq_ws_send_text,
    .destroy = qq_ws_destroy,
};

static esp_err_t qq_ingress(const claw_im_gateway_inbound_event_t *e, void *ctx)
{
    (void)ctx;
    TEST_ASSERT_EQUAL_STRING("qq", e->channel);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_qq_stop(s_current, 0));
    if (!strcmp(e->event_type, "message")) {
        bool c2c = !strcmp(e->message_id, "first") || !strncmp(e->message_id, "qq-", 3);
        TEST_ASSERT_EQUAL_STRING(c2c ? "c2c:user" : "group:group-id", e->chat_id);
        strcpy(s_last_id, e->message_id);
        atomic_fetch_add(&s_text_events, 1);
    } else {
        int index = atomic_load(&s_media_events);
        TEST_ASSERT_TRUE(index < 2);
        cJSON *root = cJSON_Parse(e->payload_json);
        TEST_ASSERT_NOT_NULL(root);
        strcpy(s_paths[index], cJSON_GetStringValue(cJSON_GetObjectItem(root, "saved_path")));
        cJSON_Delete(root);
        FILE *f = fopen(s_paths[index], "rb");
        TEST_ASSERT_NOT_NULL(f);
        char content[20];
        size_t size = fread(content, 1, sizeof(content), f);
        fclose(f);
        TEST_ASSERT_EQUAL(index ? 11 : 10, size);
        TEST_ASSERT_EQUAL_MEMORY(index ? "second-file" : "first-file", content, size);
        atomic_fetch_add(&s_media_events, 1);
    }
    return ESP_OK;
}

static void send_blocked_task(void *ptr)
{
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_gateway_send_message(ptr, &(claw_im_gateway_message_t) {
        .channel = "qq",
        .chat_id = "c2c:user",
        .message = "hold",
    }));
}

static void send_during_token_refresh_task(void *ptr)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(ptr, &(claw_im_gateway_message_t) {
        .channel = "qq",
        .chat_id = "c2c:user",
        .message = "concurrent",
    }));
}

TEST_CASE("qq token sync, websocket ownership, fragmentation, streaming upload and gating", "[im_platform][qq]")
{
    s_data_root = claw_test_runner_root();
    atomic_store(&s_random_seq, 1);
    atomic_store(&s_create_count, 0);
    atomic_store(&s_fail_create, 0);
    atomic_store(&s_mode, GOOD);
    atomic_store(&s_active_http, 0);
    atomic_store(&s_sends, 0);
    atomic_store(&s_tokens, 0);
    atomic_store(&s_uploads, 0);
    atomic_store(&s_close_count, 0);
    atomic_store(&s_active_ws, 0);
    atomic_store(&s_ws_created, 0);
    atomic_store(&s_ws_destroyed, 0);
    atomic_store(&s_identified, 0);
    atomic_store(&s_heartbeats, 0);
    atomic_store(&s_feed, 0);
    atomic_store(&s_text_events, 0);
    atomic_store(&s_media_events, 0);
    atomic_store(&s_sent_bytes, 0);
    atomic_store(&s_cancelled, false);
    atomic_store(&s_send_entered, false);
    atomic_store(&s_release_send, false);
    atomic_store(&s_block_destroy, false);
    atomic_store(&s_destroy_entered, false);
    atomic_store(&s_fail_ws_start, false);
    atomic_store(&s_block_token, false);
    atomic_store(&s_token_entered, false);
    atomic_store(&s_online, false);
    s_current = NULL;
    memset(s_paths, 0, sizeof(s_paths));
    memset(s_long_id, 0, sizeof(s_long_id));
    memset(s_last_id, 0, sizeof(s_last_id));

    im_mock_set_paths_root(s_data_root);
    im_mock_set_err_name_fn(qq_err_name);
    im_mock_set_time_fn(qq_time);
    im_mock_set_random_fn(qq_random);
    im_mock_set_task_gate(qq_task_gate);
    im_mock_set_http_ops(&s_qq_http_ops);
    im_mock_set_ws_ops(&s_qq_ws_ops);

    claw_im_gateway_handle_t g = NULL;
    claw_im_gateway_config_t gateway_config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    gateway_config.inbound_handler = qq_ingress;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&gateway_config, &g));

    claw_im_qq_config_t config = {
        .gateway = g,
        .app_id = "one",
        .app_secret = "secret",
        .storage_root_dir = s_data_root,
        .enable_inbound_attachments = true,
        .max_inbound_file_bytes = 2 * 1024 * 1024,
    };
    claw_im_qq_handle_t h = NULL;
    claw_im_qq_handle_t other = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_create(&config, &h));
    s_current = h;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_qq_create(&config, &other));
    TEST_ASSERT_NULL(other);

    atomic_store(&s_fail_create, 2);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_qq_start(h));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_qq_delete(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(h, 1000));
    im_mock_wait_claw_tasks();

    atomic_store(&s_fail_create, 0);
    atomic_store(&s_block_token, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_start(h));
    wait_flag(&s_token_entered);
    im_mock_task_t concurrent;
    im_mock_task_start(&concurrent, send_during_token_refresh_task, g);
    QQ_DELAY_MS(20);
    TEST_ASSERT_EQUAL(1, atomic_load(&s_tokens));
    atomic_store(&s_block_token, false);
    im_mock_task_join(&concurrent);
    wait_count(&s_identified, 1);
    TEST_ASSERT_EQUAL(1, atomic_load(&s_tokens));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_qq_set_credentials(h, "two", "new", 0));

    const claw_im_gateway_control_t control = {.stop_requested = qq_cancel};
    claw_im_gateway_message_t message = {
        .channel = "qq",
        .chat_id = "c2c:user",
        .message = "hello",
        .control = &control,
    };
    reset_mode(INVALID_TOKEN);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, claw_im_gateway_send_message(g, &message));
    TEST_ASSERT_EQUAL(1, atomic_load(&s_sends));
    reset_mode(GOOD);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &message));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_tokens));

    int failures[] = {BAD_OK, BAD_ID, BAD_STATUS, OVER_BODY};
    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        reset_mode(failures[i]);
        TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &message));
    }
    reset_mode(CANCEL_BODY);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_gateway_send_message(g, &message));

    char *text = im_mock_real_malloc(40001);
    TEST_ASSERT_NOT_NULL(text);
    memset(text, 'x', 40000);
    text[40000] = 0;
    message.message = text;
    reset_mode(SPLIT_FAIL);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &message));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_sends));
    reset_mode(GOOD);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &message));
    TEST_ASSERT_EQUAL(40000, atomic_load(&s_sent_bytes));
    im_mock_real_free(text);
    message.message = "hello";

    bool allocations_complete = false;
    for (int i = 0; i < 200; ++i) {
        reset_mode(GOOD);
        im_mock_alloc_start_budget(i);
        esp_err_t err = claw_im_gateway_send_message(g, &message);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            allocations_complete = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(allocations_complete);

    char path[256];
    snprintf(path, sizeof(path), "%s/upload.bin", s_data_root);
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    for (size_t i = 0; i < s_upload_size; ++i) {
        fputc((int)(i % 251), f);
    }
    fclose(f);
    const claw_im_gateway_media_t media = {
        .channel = "qq",
        .chat_id = "group:g",
        .path = path,
        .caption = "caption",
        .control = &control,
    };
    reset_mode(GOOD);
    im_mock_alloc_reset();
    im_mock_alloc_set_track_largest(true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_file(g, &media));
    im_mock_alloc_set_track_largest(false);
    TEST_ASSERT_TRUE(im_mock_alloc_largest() < 65536);

    reset_mode(BAD_OK);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, claw_im_gateway_send_image(g, &media));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_sends));
    reset_mode(CANCEL_BODY);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_gateway_send_file(g, &media));

    reset_mode(GOOD);
    atomic_store(&s_feed, 1);
    wait_count(&s_text_events, 1);
    atomic_store(&s_feed, 1);
    QQ_DELAY_MS(30);
    TEST_ASSERT_EQUAL(1, atomic_load(&s_text_events));

    memcpy(s_long_id, "ROBOT1.0_", 9);
    for (size_t i = 9; i < sizeof(s_long_id) - 1; ++i) {
        s_long_id[i] = (char)('A' + i % 26);
    }
    atomic_store(&s_feed, 5);
    wait_count(&s_text_events, 2);
    TEST_ASSERT_EQUAL(19, strlen(s_last_id));
    TEST_ASSERT_EQUAL_MEMORY("qq-", s_last_id, 3);
    atomic_store(&s_feed, 5);
    QQ_DELAY_MS(30);
    TEST_ASSERT_EQUAL(2, atomic_load(&s_text_events));

    atomic_store(&s_feed, 2);
    wait_count(&s_media_events, 2);
    TEST_ASSERT_TRUE(strcmp(s_paths[0], s_paths[1]) != 0);
    wait_count(&s_heartbeats, 1);

    reset_mode(BLOCK_BODY);
    im_mock_task_t sender;
    im_mock_task_start(&sender, send_blocked_task, g);
    wait_flag(&s_send_entered);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_qq_stop(h, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_qq_delete(h));
    atomic_store(&s_release_send, true);
    im_mock_task_join(&sender);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(h, 1000));
    im_mock_wait_claw_tasks();

    reset_mode(GOOD);
    atomic_store(&s_block_destroy, true);
    atomic_store(&s_destroy_entered, false);
    int before = atomic_load(&s_identified);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_start(h));
    wait_count(&s_identified, before + 1);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_qq_stop(h, 1));
    wait_flag(&s_destroy_entered);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_qq_delete(h));
    atomic_store(&s_block_destroy, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(h, 1000));
    im_mock_wait_claw_tasks();

    for (int bad = 3; bad <= 4; ++bad) {
        before = atomic_load(&s_identified);
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_start(h));
        wait_count(&s_identified, before + 1);
        int destroyed = atomic_load(&s_ws_destroyed);
        atomic_store(&s_feed, bad);
        wait_count(&s_ws_destroyed, destroyed + 1);
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(h, 1000));
        im_mock_wait_claw_tasks();
    }

    atomic_store(&s_fail_ws_start, true);
    before = atomic_load(&s_ws_destroyed);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_start(h));
    wait_count(&s_ws_destroyed, before + 1);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(h, 1000));
    im_mock_wait_claw_tasks();

    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_set_credentials(h, "two", "new", 2));
    before = atomic_load(&s_identified);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_start(h));
    wait_count(&s_identified, before + 1);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &message));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(h, 1000));
    im_mock_wait_claw_tasks();
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_delete(h));
    s_current = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(g, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(g));

    claw_im_gateway_handle_t second = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &g));
    TEST_ASSERT_EQUAL(ESP_OK,
                      claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &second));
    config.gateway = g;
    config.app_id = "one";
    config.enable_inbound_attachments = false;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_create(&config, &h));
    config.gateway = second;
    config.app_id = "two";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_create(&config, &other));
    before = atomic_load(&s_identified);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_start(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_start(other));
    wait_count(&s_identified, before + 2);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(h, 1000));
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(g, "qq"));
    TEST_ASSERT_TRUE(claw_im_gateway_channel_is_available(second, "qq"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(second, &message));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(other, 1000));
    im_mock_wait_claw_tasks();
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_delete(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_delete(other));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(g, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(g));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(second, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(second));

    gateway_config = (claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    gateway_config.network_ready = qq_network_online;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&gateway_config, &g));
    config.gateway = g;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_create(&config, &h));
    int token_count = atomic_load(&s_tokens);
    int ws_count = atomic_load(&s_ws_created);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_start(h));
    QQ_DELAY_MS(300);
    TEST_ASSERT_EQUAL(token_count, atomic_load(&s_tokens));
    TEST_ASSERT_EQUAL(ws_count, atomic_load(&s_ws_created));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(h, 1000));
    im_mock_wait_claw_tasks();

    before = atomic_load(&s_identified);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_start(h));
    atomic_store(&s_online, true);
    wait_count(&s_identified, before + 1);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_stop(h, 1000));
    im_mock_wait_claw_tasks();
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_qq_delete(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(g, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(g));

    TEST_ASSERT_TRUE(!atomic_load(&s_active_http) && !atomic_load(&s_active_ws) &&
                     atomic_load(&s_ws_created) == atomic_load(&s_ws_destroyed));
}
