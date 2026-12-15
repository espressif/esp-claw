/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Exercises real lifecycle/workers/protocol parsing and file streaming; no native success stubs. */
#include "cJSON.h"
#include "claw_im_tg.h"
#include "claw_json.h"
#include "claw_task.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "im_platform_mock.h"
#include "unity.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TG_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)

static const char *s_root_dir;
static const char *s_expected_message;
static size_t s_expected_offset;
static atomic_llong s_time_shift;
static atomic_uint s_random_seq = 1;
static atomic_int s_task_attempts;
static atomic_int s_fail_task;

enum {
    GOOD,
    BAD_OK,
    BAD_JSON,
    OVER_BODY,
    OVER_HEADER,
    INCOMPLETE,
    NUL_BODY,
    BAD_UTF8,
    CANCEL,
    DEADLINE,
    SELF_STOP,
    SPLIT_FAIL,
    BLOCK_SEND,
    BAD_STATUS,
    DEEP
};

static atomic_int s_mode;
static atomic_int s_calls;
static atomic_int s_active;
static atomic_int s_media_calls;
static atomic_int s_closed_calls;
static atomic_int s_polls;
static atomic_int s_sent_chars;
static atomic_bool s_cancel_flag;
static atomic_bool s_block_poll;
static atomic_bool s_poll_entered;
static atomic_bool s_send_entered;
static atomic_bool s_release_send;
static atomic_bool s_feed;
static atomic_bool s_fail_ingress;
static atomic_int s_ingress_calls, s_buttons, s_answers;
static atomic_int s_attachments;
static atomic_int s_get_files;
static claw_im_tg_handle_t s_callback_owner;
static char s_saved_path[256];

static const char *mock_err_name(esp_err_t err)
{
    (void)err;
    return "host-error";
}

static int64_t mock_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000 + atomic_load(&s_time_shift);
}

static uint32_t mock_random(void)
{
    return atomic_fetch_add(&s_random_seq, 1);
}

static bool task_gate(const claw_task_config_t *config, TaskHandle_t *out)
{
    TEST_ASSERT_TRUE(config->stack_size >= 6144 && !out);
    if (atomic_fetch_add(&s_task_attempts, 1) + 1 == atomic_load(&s_fail_task)) {
        return false;
    }
    return true;
}

static bool stop_requested(void *ctx)
{
    (void)ctx;
    return atomic_load(&s_cancel_flag);
}

typedef struct {
    esp_http_client_config_t config;
    const char *post;
    bool closed;
    bool complete;
    bool upload;
    int declared;
    int written;
    int scenario;
    const char *answer;
    size_t answer_offset;
    char *upload_bytes;
} tg_http_t;

static bool is_polling(const tg_http_t *c)
{
    return strstr(c->config.url, "/getUpdates") != NULL;
}

static bool is_file_info(const tg_http_t *c)
{
    return strstr(c->config.url, "/getFile") != NULL;
}

static bool is_download(const tg_http_t *c)
{
    return strstr(c->config.url, "/file/bot") != NULL;
}

static esp_http_client_handle_t mock_http_init(const esp_http_client_config_t *config)
{
    TEST_ASSERT_TRUE(config->disable_auto_redirect && config->crt_bundle_attach &&
                     config->timeout_ms > 0 && config->timeout_ms <= 2000);
    tg_http_t *c = im_mock_real_malloc(sizeof(*c));
    TEST_ASSERT_NOT_NULL(c);
    memset(c, 0, sizeof(*c));
    c->config = *config;
    c->scenario = is_polling(c) || is_file_info(c) || is_download(c) ? GOOD : atomic_load(&s_mode);
    atomic_fetch_add(&s_active, 1);
    return (esp_http_client_handle_t)c;
}

static esp_err_t mock_http_cleanup(esp_http_client_handle_t handle)
{
    tg_http_t *c = (tg_http_t *)handle;
    TEST_ASSERT_NOT_NULL(c);
    im_mock_real_free(c->upload_bytes);
    im_mock_real_free(c);
    atomic_fetch_sub(&s_active, 1);
    return ESP_OK;
}

static esp_err_t mock_http_close(esp_http_client_handle_t handle)
{
    tg_http_t *c = (tg_http_t *)handle;
    if (c->closed) {
        return ESP_OK;
    }
    esp_http_client_event_t event = {
        .client = handle,
        .user_data = c->config.user_data,
        .event_id = HTTP_EVENT_DISCONNECTED,
    };
    TEST_ASSERT_EQUAL(ESP_OK, c->config.event_handler(&event));
    c->closed = true;
    atomic_fetch_add(&s_closed_calls, 1);
    return ESP_OK;
}

static esp_err_t mock_http_set_header(esp_http_client_handle_t handle, const char *key, const char *value)
{
    (void)handle;
    TEST_ASSERT_EQUAL_STRING("Content-Type", key);
    TEST_ASSERT_TRUE(value[0] != '\0');
    return ESP_OK;
}

static esp_err_t mock_http_set_post_field(esp_http_client_handle_t handle, const char *body, int size)
{
    tg_http_t *c = (tg_http_t *)handle;
    TEST_ASSERT_EQUAL(strlen(body), (size_t)size);
    c->post = body;
    return ESP_OK;
}

static void emit_data(tg_http_t *c, const char *data, size_t size)
{
    esp_http_client_event_t e = {
        .client = (esp_http_client_handle_t)c,
        .user_data = c->config.user_data,
        .event_id = HTTP_EVENT_ON_DATA,
        .data = (void *)data,
        .data_len = (int)size,
    };
    (void)c->config.event_handler(&e); /* The real SDK parser ignores the returned error. */
}

static void emit_header(tg_http_t *c)
{
    char *large = NULL;
    if (c->scenario == OVER_HEADER) {
        large = im_mock_real_malloc(9001);
        TEST_ASSERT_NOT_NULL(large);
        memset(large, 'h', 9000);
        large[9000] = 0;
    }
    esp_http_client_event_t e = {
        .client = (esp_http_client_handle_t)c,
        .user_data = c->config.user_data,
        .event_id = HTTP_EVENT_ON_HEADER,
        .header_key = "Content-Type",
        .header_value = large ? large : "application/json",
    };
    (void)c->config.event_handler(&e);
    im_mock_real_free(large);
    if (c->scenario == OVER_HEADER) {
        TEST_ASSERT_TRUE(c->closed);
    }
}

static const char *reply_for_scenario(int scenario)
{
    if (scenario == BAD_OK) {
        return "{\"ok\":false,\"description\":\"nope\"}";
    }
    if (scenario == BAD_JSON) {
        return "{\"ok\":true,\"result\":{}}trailing";
    }
    if (scenario == BAD_UTF8) {
        return "{\"ok\":true,\"result\":\"\xc0\xaf\"}";
    }
    if (scenario == DEEP) {
        return "{\"ok\":true,\"result\":[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]}";
    }
    return "{\"ok\":true,\"result\":{\"message_id\":1}}";
}

static esp_err_t mock_http_perform(esp_http_client_handle_t handle)
{
    tg_http_t *c = (tg_http_t *)handle;
    const char *body = NULL;
    if (is_polling(c)) {
        atomic_fetch_add(&s_polls, 1);
        atomic_store(&s_poll_entered, true);
        while (atomic_load(&s_block_poll)) {
            TG_DELAY_MS(1);
        }
        TG_DELAY_MS(10);
        cJSON *request = cJSON_Parse(c->post);
        TEST_ASSERT_NOT_NULL(request);
        cJSON *offset = cJSON_GetObjectItem(request, "offset");
        double n = offset ? offset->valuedouble : 0;
        body = atomic_load(&s_feed) && n <= 12 ?
               "{\"ok\":true,\"result\":[{\"update_id\":10,\"message\":{\"chat\":{\"id\":1.25},\"message_id\":1,\"text\":\"bad\"}},"
               "{\"update_id\":11,\"message\":{\"chat\":{\"id\":-9007199254740991},\"message_id\":9007199254740990,\"text\":\"hello\"}},"
               "{\"update_id\":12,\"message\":{\"chat\":{\"id\":1},\"message_id\":2,\"photo\":[{\"file_id\":\"image-id\"}]}},"
               "{\"update_id\":13,\"callback_query\":{\"id\":\"cb\",\"from\":{\"id\":42},\"message\":{\"chat\":{\"id\":-88}},\"data\":\"claw:y:00000001ffffffff\"}}]}" :
               "{\"ok\":true,\"result\":[]}";
        cJSON_Delete(request);
    } else if (strstr(c->config.url, "/answerCallbackQuery")) {
        TEST_ASSERT_NOT_NULL(strstr(c->post, "\"cb\""));
        atomic_fetch_add(&s_answers, 1);
        body = "{\"ok\":true,\"result\":true}";
    } else if (is_file_info(c)) {
        atomic_fetch_add(&s_get_files, 1);
        body = "{\"ok\":true,\"result\":{\"file_path\":\"photos/file_1.jpg\"}}";
    } else if (is_download(c)) {
        body = "image-bytes";
    } else {
        int call = atomic_fetch_add(&s_calls, 1) + 1;
        int prev_budget = im_mock_alloc_set_budget(-1);
        cJSON *request = claw_json_parse_bounded(c->post, strlen(c->post), 65536);
        TEST_ASSERT_NOT_NULL(request);
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(request, "text"));
        TEST_ASSERT_NOT_NULL(text);
        if (!strcmp(text, "approval")) {
            cJSON *keys = cJSON_GetObjectItem(cJSON_GetObjectItem(request, "reply_markup"), "inline_keyboard");
            cJSON *row = cJSON_GetArrayItem(keys, 0);
            TEST_ASSERT_EQUAL_STRING("claw:y:00000001ffffffff", cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(row, 0), "callback_data")));
            TEST_ASSERT_EQUAL_STRING("claw:n:00000001ffffffff", cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(row, 1), "callback_data")));
        }
        if (s_expected_message) {
            TEST_ASSERT_EQUAL_MEMORY(s_expected_message + s_expected_offset, text, strlen(text));
            s_expected_offset += strlen(text);
        }
        atomic_fetch_add(&s_sent_chars, (int)strlen(text));
        cJSON_Delete(request);
        im_mock_alloc_set_budget(prev_budget);
        if (c->scenario == SELF_STOP) {
            TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_tg_stop(s_callback_owner, 10));
        }
        if (c->scenario == BLOCK_SEND) {
            atomic_store(&s_send_entered, true);
            while (!atomic_load(&s_release_send)) {
                TG_DELAY_MS(1);
            }
        }
        body = reply_for_scenario(c->scenario == SPLIT_FAIL && call == 2 ? BAD_OK : c->scenario);
    }
    emit_header(c);
    if (c->closed) {
        return ESP_OK;
    }
    if (c->scenario == OVER_BODY) {
        char *chunk = im_mock_real_malloc(4096);
        TEST_ASSERT_NOT_NULL(chunk);
        memset(chunk, 'x', 4096);
        for (int i = 0; i < 40 && !c->closed; ++i) {
            emit_data(c, chunk, 4096);
        }
        im_mock_real_free(chunk);
        TEST_ASSERT_TRUE(c->closed);
        return ESP_OK;
    }
    if (c->scenario == NUL_BODY) {
        emit_data(c, "bad\0json", 8);
        TEST_ASSERT_TRUE(c->closed);
        return ESP_OK;
    }
    if (c->scenario == CANCEL || c->scenario == DEADLINE) {
        emit_data(c, body, 1);
        if (c->scenario == CANCEL) {
            atomic_store(&s_cancel_flag, true);
        } else {
            atomic_store(&s_time_shift, INT64_C(31000000));
        }
        emit_data(c, body + 1, strlen(body) - 1);
        TEST_ASSERT_TRUE(c->closed);
        return ESP_OK;
    }
    emit_data(c, body, strlen(body));
    c->complete = c->scenario != INCOMPLETE;
    return ESP_OK;
}

static int mock_http_get_status_code(esp_http_client_handle_t handle)
{
    tg_http_t *c = (tg_http_t *)handle;
    return c->scenario == BAD_STATUS ? 500 : 200;
}

static bool mock_http_is_complete(esp_http_client_handle_t handle)
{
    tg_http_t *c = (tg_http_t *)handle;
    return c->complete;
}

static esp_err_t mock_http_open(esp_http_client_handle_t handle, int length)
{
    tg_http_t *c = (tg_http_t *)handle;
    c->upload = true;
    c->declared = length;
    c->upload_bytes = im_mock_real_malloc((size_t)length + 1);
    TEST_ASSERT_NOT_NULL(c->upload_bytes);
    memset(c->upload_bytes, 0, (size_t)length + 1);
    atomic_fetch_add(&s_media_calls, 1);
    return ESP_OK;
}

static int mock_http_write(esp_http_client_handle_t handle, const char *data, int length)
{
    tg_http_t *c = (tg_http_t *)handle;
    TEST_ASSERT_TRUE(c->upload && !c->closed);
    int n = length > 137 ? 137 : length;
    TEST_ASSERT_TRUE(c->written + n <= c->declared);
    memcpy(c->upload_bytes + c->written, data, (size_t)n);
    c->written += n;
    if (c->scenario == CANCEL) {
        atomic_store(&s_cancel_flag, true);
    }
    return n;
}

static int64_t mock_http_fetch_headers(esp_http_client_handle_t handle)
{
    tg_http_t *c = (tg_http_t *)handle;
    TEST_ASSERT_EQUAL(c->declared, c->written);
    TEST_ASSERT_NOT_NULL(strstr(c->upload_bytes, "filename=\"upload.txt\""));
    TEST_ASSERT_NOT_NULL(strstr(c->upload_bytes, "file-content"));
    TEST_ASSERT_NOT_NULL(strstr(c->upload_bytes, "caption"));
    c->answer = reply_for_scenario(c->scenario);
    emit_header(c);
    emit_data(c, c->answer, 4);
    c->answer_offset = 4;
    return (int64_t)strlen(c->answer);
}

static int mock_http_read(esp_http_client_handle_t handle, char *data, int length)
{
    tg_http_t *c = (tg_http_t *)handle;
    TEST_ASSERT_TRUE(c->answer && !c->closed);
    int n = (int)(strlen(c->answer) - c->answer_offset);
    if (n > length) {
        n = length;
    }
    memcpy(data, c->answer + c->answer_offset, (size_t)n);
    emit_data(c, data, (size_t)n);
    c->answer_offset += (size_t)n;
    c->complete = c->answer_offset == strlen(c->answer) && c->scenario != INCOMPLETE;
    return n;
}

static const im_http_mock_ops_t s_http_ops = {
    .init = mock_http_init,
    .cleanup = mock_http_cleanup,
    .close = mock_http_close,
    .set_header = mock_http_set_header,
    .set_post_field = mock_http_set_post_field,
    .perform = mock_http_perform,
    .get_status_code = mock_http_get_status_code,
    .open = mock_http_open,
    .write = mock_http_write,
    .fetch_headers = mock_http_fetch_headers,
    .read = mock_http_read,
    .is_complete = mock_http_is_complete,
};

static esp_err_t ingress_handler(const claw_im_gateway_inbound_event_t *event, void *ctx)
{
    (void)ctx;
    TEST_ASSERT_EQUAL_STRING("telegram", event->channel);
    if (!strcmp(event->event_type, CLAW_IM_APPROVAL_EVENT)) {
        TEST_ASSERT_EQUAL_STRING("-88", event->chat_id);
        TEST_ASSERT_EQUAL_STRING("42", event->sender_id);
        TEST_ASSERT_EQUAL_STRING("claw:y:00000001ffffffff", event->text);
        atomic_fetch_add(&s_buttons, 1);
    } else if (!strcmp(event->event_type, "message")) {
        TEST_ASSERT_EQUAL_STRING("-9007199254740991", event->chat_id);
        TEST_ASSERT_EQUAL_STRING("9007199254740990", event->message_id);
        TEST_ASSERT_EQUAL_STRING("hello", event->text);
        atomic_fetch_add(&s_ingress_calls, 1);
        if (atomic_exchange(&s_fail_ingress, false)) {
            return ESP_ERR_TIMEOUT;
        }
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_tg_stop(s_callback_owner, 10));
    } else {
        cJSON *payload = cJSON_Parse(event->payload_json);
        TEST_ASSERT_NOT_NULL(payload);
        const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "saved_path"));
        TEST_ASSERT_NOT_NULL(path);
        strcpy(s_saved_path, path);
        FILE *f = fopen(path, "rb");
        TEST_ASSERT_NOT_NULL(f);
        char bytes[32];
        TEST_ASSERT_EQUAL(11, fread(bytes, 1, sizeof(bytes), f));
        TEST_ASSERT_EQUAL_MEMORY("image-bytes", bytes, 11);
        fclose(f);
        cJSON_Delete(payload);
        atomic_fetch_add(&s_attachments, 1);
    }
    return ESP_OK;
}

static void wait_true(atomic_bool *flag)
{
    for (int i = 0; i < 3000 && !atomic_load(flag); ++i) {
        TG_DELAY_MS(1);
    }
    TEST_ASSERT_TRUE(atomic_load(flag));
}

static void reset_mode(int value)
{
    atomic_store(&s_mode, value);
    atomic_store(&s_calls, 0);
    atomic_store(&s_sent_chars, 0);
    atomic_store(&s_cancel_flag, false);
    atomic_store(&s_time_shift, 0);
}

static void send_task(void *arg)
{
    claw_im_gateway_handle_t g = arg;
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_gateway_send_message(g, &(claw_im_gateway_message_t) {
        .channel = "telegram",
        .chat_id = "1",
        .message = "hold",
    }));
}

TEST_CASE("telegram lifecycle, real worker shutdown, bounded JSON, controls and ingress", "[im_platform][telegram]")
{
    s_root_dir = claw_test_runner_root();
    s_expected_message = NULL;
    s_expected_offset = 0;
    atomic_store(&s_time_shift, 0);
    atomic_store(&s_random_seq, 1);
    atomic_store(&s_task_attempts, 0);
    atomic_store(&s_fail_task, 0);
    atomic_store(&s_mode, GOOD);
    atomic_store(&s_calls, 0);
    atomic_store(&s_active, 0);
    atomic_store(&s_media_calls, 0);
    atomic_store(&s_closed_calls, 0);
    atomic_store(&s_polls, 0);
    atomic_store(&s_sent_chars, 0);
    atomic_store(&s_cancel_flag, false);
    atomic_store(&s_block_poll, false);
    atomic_store(&s_poll_entered, false);
    atomic_store(&s_send_entered, false);
    atomic_store(&s_release_send, false);
    atomic_store(&s_feed, false);
    atomic_store(&s_fail_ingress, false);
    atomic_store(&s_ingress_calls, 0);
    atomic_store(&s_attachments, 0);
    atomic_store(&s_get_files, 0);
    s_callback_owner = NULL;
    memset(s_saved_path, 0, sizeof(s_saved_path));

    im_mock_set_paths_root(s_root_dir);
    im_mock_set_time_fn(mock_time);
    im_mock_set_random_fn(mock_random);
    im_mock_set_err_name_fn(mock_err_name);
    im_mock_set_task_gate(task_gate);
    im_mock_set_http_ops(&s_http_ops);

    claw_im_gateway_config_t gateway_config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    gateway_config.inbound_handler = ingress_handler;
    claw_im_gateway_handle_t g = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&gateway_config, &g));

    claw_im_tg_config_t config = {
        .gateway = g,
        .bot_token = "123:token",
        .storage_root_dir = s_root_dir,
        .enable_inbound_attachments = true,
        .max_inbound_file_bytes = 2 * 1024 * 1024,
    };
    claw_im_tg_handle_t h = NULL;
    claw_im_tg_handle_t duplicate = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_create(&config, &h));
    s_callback_owner = h;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_tg_create(&config, &duplicate));
    TEST_ASSERT_NULL(duplicate);
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(g, "telegram"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_tg_set_token(h, "bad/token"));

    atomic_store(&s_fail_task, 2);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_tg_start(h));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_tg_delete(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_stop(h, 1000));
    im_mock_wait_claw_tasks();

    atomic_store(&s_fail_task, 0);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_start(h));
    wait_true(&s_poll_entered);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_tg_set_token(h, "new:token"));
    TEST_ASSERT_TRUE(claw_im_gateway_channel_is_available(g, "telegram"));

    const claw_im_gateway_control_t control = {.stop_requested = stop_requested};
    claw_im_gateway_message_t message = {
        .channel = "telegram",
        .chat_id = "1",
        .message = "hello",
        .control = &control,
    };
    reset_mode(GOOD);
    claw_im_gateway_message_t approval = message;
    approval.message = "approval";
    approval.approval_session = 1;
    approval.approval_request = UINT32_MAX;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &approval));
    const int failures[] = {
        BAD_OK, BAD_JSON, OVER_BODY, OVER_HEADER, INCOMPLETE, NUL_BODY, BAD_UTF8, BAD_STATUS, DEEP
    };
    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        reset_mode(failures[i]);
        TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &message));
        TEST_ASSERT_EQUAL(1, atomic_load(&s_calls));
    }

    reset_mode(CANCEL);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_gateway_send_message(g, &message));
    reset_mode(DEADLINE);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_gateway_send_message(g, &message));
    reset_mode(SELF_STOP);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &message));

    char *text = malloc(40003);
    TEST_ASSERT_NOT_NULL(text);
    memset(text, 'a', 40000);
    text[40000] = 0;
    message.message = text;
    reset_mode(SPLIT_FAIL);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, claw_im_gateway_send_message(g, &message));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_calls));
    reset_mode(GOOD);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &message));
    TEST_ASSERT_EQUAL(40000, atomic_load(&s_sent_chars));

    memset(text, 'a', 4094);
    memcpy(text + 4094, "中", 3);
    memset(text + 4097, 'b', 4096);
    text[8193] = 0;
    s_expected_message = text;
    s_expected_offset = 0;
    reset_mode(GOOD);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(g, &message));
    TEST_ASSERT_EQUAL(8193, s_expected_offset);
    s_expected_message = NULL;
    free(text);
    message.message = "hello";

    bool allocation_complete = false;
    for (int n = 0; n < 100; ++n) {
        reset_mode(GOOD);
        im_mock_alloc_start_budget(n);
        esp_err_t err = claw_im_gateway_send_message(g, &message);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            allocation_complete = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(allocation_complete);

    reset_mode(GOOD);
    atomic_store(&s_cancel_flag, true);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_gateway_send_message(g, &message));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_calls));

    char path[256];
    snprintf(path, sizeof(path), "%s/upload.txt", s_root_dir);
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    fputs("file-content", file);
    fclose(file);
    const claw_im_gateway_media_t media = {
        .channel = "telegram",
        .chat_id = "1",
        .path = path,
        .caption = "caption",
        .control = &control,
    };
    reset_mode(BAD_OK);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, claw_im_gateway_send_file(g, &media));
    reset_mode(GOOD);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_image(g, &media));
    reset_mode(CANCEL);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_gateway_send_file(g, &media));

    reset_mode(GOOD);
    atomic_store(&s_buttons, 0);
    atomic_store(&s_answers, 0);
    atomic_store(&s_fail_ingress, true);
    atomic_store(&s_feed, true);
    for (int i = 0; i < 6000 && (!atomic_load(&s_attachments) || !atomic_load(&s_answers)); ++i) {
        TG_DELAY_MS(1);
    }
    TEST_ASSERT_EQUAL(1, atomic_load(&s_buttons));
    TEST_ASSERT_EQUAL(1, atomic_load(&s_answers));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_ingress_calls));
    TEST_ASSERT_EQUAL(1, atomic_load(&s_attachments));
    TEST_ASSERT_EQUAL(1, atomic_load(&s_get_files));
    atomic_store(&s_feed, false);

    reset_mode(BLOCK_SEND);
    im_mock_task_t sender;
    im_mock_task_start(&sender, send_task, g);
    wait_true(&s_send_entered);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_tg_stop(h, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_tg_delete(h));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_tg_start(h));
    atomic_store(&s_release_send, true);
    im_mock_task_join(&sender);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_stop(h, 1000));
    im_mock_wait_claw_tasks();

    atomic_store(&s_block_poll, true);
    atomic_store(&s_poll_entered, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_start(h));
    wait_true(&s_poll_entered);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_tg_stop(h, 1));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_tg_delete(h));
    atomic_store(&s_block_poll, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_stop(h, 1000));
    im_mock_wait_claw_tasks();

    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_set_token(h, ""));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_tg_start(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_delete(h));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_active));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(g, 1000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(g));

    reset_mode(GOOD);
    claw_im_gateway_handle_t other = NULL;
    claw_im_tg_handle_t two = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &g));
    TEST_ASSERT_EQUAL(ESP_OK,
                      claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &other));
    config.gateway = g;
    config.enable_inbound_attachments = false;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_create(&config, &h));
    config.gateway = other;
    config.bot_token = "456:other";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_create(&config, &two));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_start(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_start(two));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_stop(h, 1000));
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(g, "telegram"));
    TEST_ASSERT_TRUE(claw_im_gateway_channel_is_available(other, "telegram"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(other, &message));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_stop(two, 1000));
    im_mock_wait_claw_tasks();

    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_delete(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_tg_delete(two));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(g, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(g));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(other, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(other));
    TEST_ASSERT_TRUE(atomic_load(&s_closed_calls) >= 5);
    TEST_ASSERT_EQUAL(0, atomic_load(&s_active));
}
