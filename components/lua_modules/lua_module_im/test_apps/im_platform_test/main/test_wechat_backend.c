/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_json.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "im_platform_mock.h"
#include "unity.h"
#include "wechat_download.h"
#include "wechat_internal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WB_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)

static const char *s_data_root;
static atomic_uint s_random_seq = 1;
static atomic_int s_task_count;
static atomic_int s_fail_task;
static atomic_int s_polls[2];
static atomic_int s_sends[2];
static atomic_int s_events[2];
static atomic_int s_media[2];
static atomic_bool s_block_poll;
static atomic_bool s_poll_entered;
static atomic_bool s_block_event;
static atomic_bool s_event_entered;
static atomic_bool s_block_send;
static atomic_bool s_send_entered;
static atomic_bool s_block_download;
static atomic_bool s_download_entered;
static atomic_bool s_saw_cursor;
static atomic_bool s_self_stop;
static atomic_bool s_correct_snapshot;
static claw_im_wechat_handle_t s_owner;
static char s_media_paths[2][CLAW_IM_PATH_BYTES];
static const char *s_reply[2];
static const char *s_expected_context;

static const char *mock_err_name(esp_err_t e)
{
    (void)e;
    return "host-error";
}

static uint32_t mock_random(void)
{
    return atomic_fetch_add(&s_random_seq, 1);
}

static void mock_fill_random(void *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        ((unsigned char *)p)[i] = (unsigned char)(i + 1);
    }
}

static int64_t mock_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static bool task_gate(const claw_task_config_t *c, TaskHandle_t *out)
{
    TEST_ASSERT_TRUE(!out && c->stack_size >= 6144);
    if (atomic_fetch_add(&s_task_count, 1) + 1 == atomic_load(&s_fail_task)) {
        return false;
    }
    return true;
}

static esp_err_t mock_http_cleanup(esp_http_client_handle_t client)
{
    (void)client;
    TEST_FAIL_MESSAGE("unexpected esp_http_client_cleanup");
    return ESP_FAIL;
}

static const im_http_mock_ops_t s_http_ops = {
    .cleanup = mock_http_cleanup,
};

static void wait_flag(atomic_bool *v)
{
    for (int i = 0; i < 8000 && !atomic_load(v); i++) {
        WB_DELAY_MS(1);
    }
    TEST_ASSERT_TRUE(atomic_load(v));
}

static void wait_count(atomic_int *v, int n)
{
    for (int i = 0; i < 10000 && atomic_load(v) < n; i++) {
        WB_DELAY_MS(1);
    }
    TEST_ASSERT_TRUE(atomic_load(v) >= n);
}

static esp_err_t mock_wechat_poll(claw_im_wechat_api_handle_t api, const char *cursor, uint32_t ms,
                                  const claw_im_gateway_control_t *control, cJSON **out)
{
    (void)control;
    TEST_ASSERT_TRUE(ms > 0 && ms <= 55000);
    int index = !strcmp(api->token, "two") ? 1 : 0;
    atomic_fetch_add(&s_polls[index], 1);
    atomic_store(&s_poll_entered, true);
    while (atomic_load(&s_block_poll)) {
        WB_DELAY_MS(1);
    }
    if (api->stop_requested(api->stop_ctx)) {
        *out = NULL;
        return CLAW_IM_ERR_CANCELLED;
    }
    if (cursor && *cursor) {
        atomic_store(&s_saw_cursor, true);
    }
    const char *body = (!cursor || !*cursor) && s_reply[index] ?
                       s_reply[index] :
                       "{\"get_updates_buf\":\"next\",\"msgs\":[],\"longpolling_timeout_ms\":35000}";
    return wechat_api_parse_json(body, strlen(body), out);
}

static esp_err_t mock_wechat_send_text(claw_im_wechat_api_handle_t api, const claw_im_gateway_message_t *m,
                                       const char *context)
{
    TEST_ASSERT_TRUE(m->message && m->chat_id);
    atomic_fetch_add(&s_sends[!strcmp(api->token, "two") ? 1 : 0], 1);
    atomic_store(&s_send_entered, true);
    while (atomic_load(&s_block_send)) {
        WB_DELAY_MS(1);
    }
    if (s_expected_context) {
        TEST_ASSERT_NOT_NULL(context);
        TEST_ASSERT_EQUAL_STRING(s_expected_context, context);
        atomic_store(&s_correct_snapshot, true);
    }
    return ESP_OK;
}

static esp_err_t mock_wechat_send_image(claw_im_wechat_api_handle_t api, const claw_im_gateway_media_t *m,
                                        const char *context)
{
    (void)api;
    (void)m;
    (void)context;
    return ESP_OK;
}

static esp_err_t mock_wechat_download(const claw_im_wechat_download_config_t *c, size_t *bytes)
{
    TEST_ASSERT_EQUAL_STRING("https://cdn.test/image", c->url);
    TEST_ASSERT_EQUAL(2 * 1024 * 1024, c->max_plaintext_bytes);
    atomic_store(&s_download_entered, true);
    while (atomic_load(&s_block_download)) {
        WB_DELAY_MS(1);
    }
    const unsigned char data[] = {0, 1, 2, 3, 4, 255};
    esp_err_t err = claw_im_attachment_save_buffer_to_file(c->path, data, sizeof(data), c->control);
    *bytes = err == ESP_OK ? sizeof(data) : 0;
    return err;
}

static const im_wechat_backend_ops_t s_backend_ops = {
    .poll = mock_wechat_poll,
    .send_text = mock_wechat_send_text,
    .send_image = mock_wechat_send_image,
    .download_file = mock_wechat_download,
};

static esp_err_t inbound_handler(const claw_im_gateway_inbound_event_t *e, void *ctx)
{
    int index = (int)(intptr_t)ctx;
    TEST_ASSERT_EQUAL_STRING("wechat", e->channel);
    TEST_ASSERT_TRUE(e->timestamp_ms > 1000000000000LL);
    if (atomic_load(&s_self_stop)) {
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_stop(s_owner, 10));
    }
    if (e->payload_json) {
        TEST_ASSERT_TRUE(atomic_load(&s_events[index]) > 0); /* Text always precedes media. */
        cJSON *p = cJSON_Parse(e->payload_json);
        TEST_ASSERT_NOT_NULL(p);
        const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(p, "path"));
        if (!path) {
            path = cJSON_GetStringValue(cJSON_GetObjectItem(p, "saved_path"));
        }
        TEST_ASSERT_TRUE(path && strlen(path) < sizeof(s_media_paths[0]));
        int n = atomic_load(&s_media[index]);
        TEST_ASSERT_TRUE(n < 2);
        strcpy(s_media_paths[n], path);
        cJSON_Delete(p);
        atomic_fetch_add(&s_media[index], 1);
    } else {
        TEST_ASSERT_TRUE(e->text && *e->text);
        atomic_fetch_add(&s_events[index], 1);
        atomic_store(&s_event_entered, true);
        while (atomic_load(&s_block_event)) {
            WB_DELAY_MS(1);
        }
    }
    return ESP_OK;
}

static claw_im_gateway_handle_t create_gateway(int index)
{
    claw_im_gateway_handle_t g = NULL;
    claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    config.inbound_handler = inbound_handler;
    config.inbound_user_ctx = (void *)(intptr_t)index;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&config, &g));
    return g;
}

static claw_im_wechat_handle_t create_backend(claw_im_gateway_handle_t g, const char *token)
{
    claw_im_wechat_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_create(&(claw_im_wechat_config_t) {
        .gateway = g,
        .client = &(claw_im_wechat_client_config_t) {.token = token},
        .storage_root_dir = s_data_root,
        .enable_inbound_attachments = true,
        .max_inbound_file_bytes = 2 * 1024 * 1024,
    }, &h));
    return h;
}

static void reset_state(void)
{
    atomic_store(&s_task_count, 0);
    atomic_store(&s_fail_task, 0);
    for (int i = 0; i < 2; i++) {
        atomic_store(&s_polls[i], 0);
        atomic_store(&s_sends[i], 0);
        atomic_store(&s_events[i], 0);
        atomic_store(&s_media[i], 0);
        s_reply[i] = NULL;
    }
    atomic_store(&s_block_poll, false);
    atomic_store(&s_poll_entered, false);
    atomic_store(&s_block_event, false);
    atomic_store(&s_event_entered, false);
    atomic_store(&s_block_send, false);
    atomic_store(&s_send_entered, false);
    atomic_store(&s_block_download, false);
    atomic_store(&s_download_entered, false);
    atomic_store(&s_saw_cursor, false);
    atomic_store(&s_self_stop, false);
    atomic_store(&s_correct_snapshot, false);
    s_expected_context = NULL;
}

static void dispose_pair(claw_im_wechat_handle_t h, claw_im_gateway_handle_t g)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_stop(h, 1000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_delete(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(g, 1000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(g));
}

static esp_err_t send_msg(claw_im_gateway_handle_t g, const char *event)
{
    return claw_im_gateway_send_message(g, &(claw_im_gateway_message_t) {
        .channel = "wechat",
        .chat_id = "chat",
        .message = "reply",
        .event_type = event,
    });
}

static void sender_task(void *ctx)
{
    TEST_ASSERT_EQUAL(ESP_OK, send_msg(ctx, NULL));
}

static void parse_tests(void)
{
    const char *valid =
        "{\"message_id\":\"9007199254740993\",\"from_user_id\":\"chat\",\"item_list\":[{\"type\":1,"
        "\"text_item\":{\"text\":\"hello\"}}]}";
    wechat_message_t *m = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, wechat_message_parse(cJSON_Parse(valid), &m, NULL));
    TEST_ASSERT_EQUAL_STRING("9007199254740993", m->id);
    TEST_ASSERT_EQUAL_STRING("hello", m->text);
    wechat_message_delete(m);

    for (int i = 0; i < 10; i++) {
        cJSON *root = cJSON_Parse(valid);
        TEST_ASSERT_NOT_NULL(root);
        im_mock_alloc_start_budget(i);
        esp_err_t err = wechat_message_parse(root, &m, NULL);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
            TEST_ASSERT_NULL(m);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            wechat_message_delete(m);
        }
    }

    const char *invalid[] = {
        "{\"message_id\":9007199254740992,\"from_user_id\":\"chat\",\"item_list\":[]}",
        "{\"message_id\":1.5,\"from_user_id\":\"chat\",\"item_list\":[]}",
        "{\"message_id\":1,\"message_id\":2,\"from_user_id\":\"chat\",\"item_list\":[]}",
        "{\"message_id\":1,\"from_user_id\":\"chat\",\"item_list\":[{\"type\":2,\"image_item\":{"
        "\"media\":{\"full_url\":\"http://bad.test\"}}}]}",
        "{\"message_id\":1,\"from_user_id\":\"chat\",\"item_list\":[{\"type\":2,\"image_item\":{"
        "\"media\":{\"full_url\":\"https://cdn.test/image\",\"aes_key\":\"invalid\"}}}]}",
        "{\"message_id\":1,\"from_user_id\":\"chat\",\"item_list\":[{\"type\":1.5}]}",
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        TEST_ASSERT_NOT_EQUAL(ESP_OK, wechat_message_parse(cJSON_Parse(invalid[i]), &m, NULL));
        TEST_ASSERT_NULL(m);
    }

    cJSON *root = cJSON_Parse(valid);
    char *long_text = im_mock_real_malloc(CLAW_IM_TEXT_BYTES + 2);
    TEST_ASSERT_NOT_NULL(long_text);
    memset(long_text, 'a', CLAW_IM_TEXT_BYTES);
    long_text[CLAW_IM_TEXT_BYTES] = 0;
    cJSON *part = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(root, "item_list"), 0), "text_item");
    TEST_ASSERT_NOT_NULL(cJSON_SetValuestring(cJSON_GetObjectItem(part, "text"), long_text));
    TEST_ASSERT_EQUAL(ESP_OK, wechat_message_parse(root, &m, NULL));
    TEST_ASSERT_EQUAL(CLAW_IM_TEXT_BYTES, strlen(m->text));
    wechat_message_delete(m);

    root = cJSON_Parse(valid);
    part = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(root, "item_list"), 0), "text_item");
    long_text[CLAW_IM_TEXT_BYTES] = 'a';
    long_text[CLAW_IM_TEXT_BYTES + 1] = 0;
    TEST_ASSERT_NOT_NULL(cJSON_SetValuestring(cJSON_GetObjectItem(part, "text"), long_text));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, wechat_message_parse(root, &m, NULL));
    TEST_ASSERT_NULL(m);
    im_mock_real_free(long_text);
}

static void wire_id_tests(void)
{
    /* These are unquoted uint64 values as returned by getupdates, not doubles constructed after parsing. */
    const char *ids[] = {
        "0", "9007199254740991", "9007199254740992", "9007199254740993",
        "18446744073709551614", "18446744073709551615",
    };
    for (unsigned i = 0; i < sizeof(ids) / sizeof(*ids); i++) {
        char wire[256];
        snprintf(wire, sizeof(wire),
                 "{\"message_id\":%s,\"from_user_id\":\"chat\",\"group_id\":null,"
                 "\"item_list\":[{\"type\":1,\"text_item\":{\"text\":\"你好\"}}]}",
                 ids[i]);
        cJSON *root = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, wechat_api_parse_json(wire, strlen(wire), &root));
        wechat_message_t *m = NULL;
        const char *field = "unchanged";
        TEST_ASSERT_EQUAL(ESP_OK, wechat_message_parse(root, &m, &field));
        TEST_ASSERT_NULL(field);
        TEST_ASSERT_EQUAL_STRING(ids[i], m->id);
        TEST_ASSERT_EQUAL_STRING("你好", m->text);
        wechat_message_delete(m);
    }

    const char *invalid[] = {
        "{\"message_id\":18446744073709551616,\"from_user_id\":\"chat\",\"item_list\":[]}",
        "{\"message_id\":-1,\"from_user_id\":\"chat\",\"item_list\":[]}",
        "{\"message_id\":1.5,\"from_user_id\":\"chat\",\"item_list\":[]}",
        "{\"message_id\":9007199254740992,\"message_id\":9007199254740993,\"from_user_id\":\"chat\",\"item_list\":[]}",
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        cJSON *root = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, wechat_api_parse_json(invalid[i], strlen(invalid[i]), &root));
        wechat_message_t *m = NULL;
        const char *field = NULL;
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, wechat_message_parse(root, &m, &field));
        TEST_ASSERT_NULL(m);
        TEST_ASSERT_NOT_NULL(field);
        TEST_ASSERT_EQUAL_STRING("message_id", field);
    }

    /* Decoded object keys locate IDs, so escaped spellings work too. Strings and unrelated numbers are preserved. */
    const char *wire =
        " {\"msgs\":[{\"message\\u005fid\" : 18446744073709551615,\"item_list\":[],"
        "\"text\":\"\\\"message_id\\\":9007199254740993\\\\\",\"seq\":42}],\"ret\":0} ";
    cJSON *root = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, wechat_api_parse_json(wire, strlen(wire), &root));
    cJSON *item = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "msgs"), 0);
    TEST_ASSERT_EQUAL_STRING("18446744073709551615", cJSON_GetStringValue(cJSON_GetObjectItem(item, "message_id")));
    TEST_ASSERT_EQUAL_STRING("\"message_id\":9007199254740993\\",
                             cJSON_GetStringValue(cJSON_GetObjectItem(item, "text")));
    TEST_ASSERT_TRUE(cJSON_IsNumber(cJSON_GetObjectItem(item, "seq")));
    cJSON_Delete(root);
    root = NULL;

    bool complete = false;
    for (int point = 0; point < 80; point++) {
        im_mock_alloc_start_budget(point);
        esp_err_t err = wechat_api_parse_json(wire, strlen(wire), &root);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
            TEST_ASSERT_NULL(root);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            cJSON_Delete(root);
            root = NULL;
            complete = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(complete);
}

TEST_CASE("wechat backend lifecycle, message parsing, wire IDs and concurrency", "[im_platform][wechat_backend]")
{
    s_data_root = claw_test_runner_root();
    atomic_store(&s_random_seq, 1);
    s_owner = NULL;
    memset(s_media_paths, 0, sizeof(s_media_paths));

    im_mock_set_paths_root(s_data_root);
    im_mock_set_err_name_fn(mock_err_name);
    im_mock_set_random_fn(mock_random);
    im_mock_set_fill_random_fn(mock_fill_random);
    im_mock_set_time_fn(mock_time);
    im_mock_set_task_gate(task_gate);
    im_mock_set_http_ops(&s_http_ops);
    im_mock_set_wechat_backend_ops(&s_backend_ops);

    parse_tests();
    wire_id_tests();

    for (int i = 0; i < 14; i++) {
        claw_im_gateway_handle_t g = create_gateway(0);
        claw_im_wechat_handle_t h = NULL;
        im_mock_alloc_start_budget(i);
        esp_err_t err = claw_im_wechat_create(&(claw_im_wechat_config_t) {
            .gateway = g,
        }, &h);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
            TEST_ASSERT_NULL(h);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_delete(h));
        }
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(g, 1000));
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(g));
    }

    for (int i = 1; i <= 2; i++) {
        reset_state();
        claw_im_gateway_handle_t g = create_gateway(0);
        s_owner = create_backend(g, "one");
        atomic_store(&s_fail_task, i);
        TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_wechat_start(s_owner));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_delete(s_owner));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_start(s_owner));
        dispose_pair(s_owner, g);
        im_mock_wait_claw_tasks();
    }

    reset_state();
    claw_im_gateway_handle_t g = create_gateway(0);
    s_owner = create_backend(g, "one");
    atomic_store(&s_block_poll, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_start(s_owner));
    wait_flag(&s_poll_entered);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
    claw_im_wechat_set_client(s_owner, &(claw_im_wechat_client_config_t) {
        .token = "two"
    }));
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_wechat_stop(s_owner, 10));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_delete(s_owner));
    atomic_store(&s_block_poll, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_stop(s_owner, 1000));
    TEST_ASSERT_EQUAL(ESP_OK,
    claw_im_wechat_set_client(s_owner, &(claw_im_wechat_client_config_t) {
        .token = "two"
    }));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_start(s_owner));
    TEST_ASSERT_EQUAL(ESP_OK, send_msg(g, NULL));
    TEST_ASSERT_EQUAL(1, atomic_load(&s_sends[1]));
    dispose_pair(s_owner, g);
    im_mock_wait_claw_tasks();

    reset_state();
    g = create_gateway(0);
    s_owner = create_backend(g, "one");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_start(s_owner));
    for (int i = 0; i < 8; i++) {
        TEST_ASSERT_EQUAL(ESP_OK, send_msg(g, "agent_stage"));
    }
    TEST_ASSERT_EQUAL(6, atomic_load(&s_sends[0]));
    TEST_ASSERT_EQUAL(ESP_OK, send_msg(g, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, send_msg(g, "agent_stage"));
    TEST_ASSERT_EQUAL(8, atomic_load(&s_sends[0]));

    char token[2049];
    memset(token, 'x', sizeof(token) - 1);
    token[sizeof(token) - 1] = 0;
    for (int i = 0; i < 32; i++) {
        char chat[24];
        snprintf(chat, sizeof(chat), "chat%d", i);
        TEST_ASSERT_EQUAL(ESP_OK, wechat_remember_context(s_owner, chat, token));
    }
    TEST_ASSERT_TRUE(s_owner->context_bytes <= WECHAT_CONTEXT_TOTAL_BYTES);
    TEST_ASSERT_EQUAL(ESP_OK, wechat_remember_context(s_owner, "chat", "before"));
    s_expected_context = "before";
    atomic_store(&s_block_send, true);
    atomic_store(&s_send_entered, false);
    im_mock_task_t sending;
    im_mock_task_start(&sending, sender_task, g);
    wait_flag(&s_send_entered);
    TEST_ASSERT_EQUAL(ESP_OK, wechat_remember_context(s_owner, "chat", "after"));
    atomic_store(&s_block_send, false);
    im_mock_task_join(&sending);
    TEST_ASSERT_TRUE(atomic_load(&s_correct_snapshot));
    s_expected_context = NULL;
    dispose_pair(s_owner, g);
    im_mock_wait_claw_tasks();

    reset_state();
    /* Slow callbacks fill the bounded queue. Retained cursor allows redelivery; dedup suppresses duplicates. */
    cJSON *batch = cJSON_CreateObject();
    cJSON *list = cJSON_AddArrayToObject(batch, "msgs");
    TEST_ASSERT_NOT_NULL(list);
    TEST_ASSERT_NOT_NULL(cJSON_AddStringToObject(batch, "get_updates_buf", "next"));
    for (int i = 0; i < 12; i++) {
        cJSON *m = cJSON_CreateObject();
        TEST_ASSERT_TRUE(m && cJSON_AddItemToArray(list, m));
        TEST_ASSERT_TRUE(cJSON_AddNumberToObject(m, "message_id", i) &&
                         cJSON_AddStringToObject(m, "from_user_id", "chat"));
        cJSON *items = cJSON_AddArrayToObject(m, "item_list");
        cJSON *item = cJSON_CreateObject();
        TEST_ASSERT_TRUE(items && item && cJSON_AddItemToArray(items, item) &&
                         cJSON_AddNumberToObject(item, "type", 1));
        TEST_ASSERT_NOT_NULL(cJSON_AddStringToObject(cJSON_AddObjectToObject(item, "text_item"), "text", "hello"));
    }
    char *wire = cJSON_PrintUnformatted(batch);
    TEST_ASSERT_NOT_NULL(wire);
    cJSON_Delete(batch);
    s_reply[0] = wire;
    g = create_gateway(0);
    s_owner = create_backend(g, "one");
    atomic_store(&s_block_event, true);
    atomic_store(&s_self_stop, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_start(s_owner));
    wait_flag(&s_event_entered);
    wait_count(&s_polls[0], 2);
    TEST_ASSERT_FALSE(atomic_load(&s_saw_cursor));
    atomic_store(&s_block_event, false);
    wait_count(&s_events[0], 12);
    wait_flag(&s_saw_cursor);
    TEST_ASSERT_EQUAL(12, atomic_load(&s_events[0]));
    dispose_pair(s_owner, g);
    im_mock_wait_claw_tasks();
    free(wire);

    reset_state();
    /* A malformed message does not prevent admission of adjacent large IDs. */
    s_reply[0] =
        "{\"get_updates_buf\":\"next\",\"msgs\":["
        "{\"message_id\":-1,\"from_user_id\":\"chat\",\"item_list\":[]},"
        "{\"message_id\":9007199254740992,\"from_user_id\":\"chat\",\"context_token\":\"wire-context\","
        "\"item_list\":[{\"type\":1,\"text_item\":{\"text\":\"你好\"}}]},"
        "{\"message_id\":9007199254740993,\"from_user_id\":\"chat\",\"context_token\":\"wire-context\","
        "\"item_list\":[{\"type\":1,\"text_item\":{\"text\":\"hello\"}}]},"
        "{\"message_id\":9007199254740993,\"from_user_id\":\"chat\",\"item_list\":[]}]}";
    g = create_gateway(0);
    s_owner = create_backend(g, "one");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_start(s_owner));
    wait_count(&s_events[0], 2);
    wait_flag(&s_saw_cursor);
    TEST_ASSERT_EQUAL(2, atomic_load(&s_events[0]));
    s_expected_context = "wire-context";
    TEST_ASSERT_EQUAL(ESP_OK, send_msg(g, NULL));
    TEST_ASSERT_TRUE(atomic_load(&s_correct_snapshot));
    dispose_pair(s_owner, g);
    im_mock_wait_claw_tasks();

    reset_state();
    s_reply[0] =
        "{\"get_updates_buf\":\"next\",\"msgs\":[{\"message_id\":\"9007199254740993\",\"from_user_id\":\"chat\","
        "\"item_list\":[{\"type\":2,\"image_item\":{\"media\":{\"full_url\":\"https://cdn.test/image\"}}},"
        "{\"type\":1,\"text_item\":{\"text\":\"hello\"}},"
        "{\"type\":2,\"image_item\":{\"media\":{\"full_url\":\"https://cdn.test/image\"}}}]}]}";
    g = create_gateway(0);
    s_owner = create_backend(g, "one");
    atomic_store(&s_block_download, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_start(s_owner));
    wait_flag(&s_download_entered);
    wait_count(&s_polls[0], 3);
    TEST_ASSERT_TRUE(atomic_load(&s_events[0]) == 1 && !atomic_load(&s_media[0]));
    atomic_store(&s_block_download, false);
    wait_count(&s_media[0], 2);
    TEST_ASSERT_TRUE(strcmp(s_media_paths[0], s_media_paths[1]) != 0);
    dispose_pair(s_owner, g);
    im_mock_wait_claw_tasks();

    reset_state();
    g = create_gateway(0);
    s_owner = create_backend(g, "one");
    claw_im_gateway_handle_t g2 = create_gateway(1);
    claw_im_wechat_handle_t two = create_backend(g2, "two");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_start(s_owner));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_start(two));
    TEST_ASSERT_EQUAL(ESP_OK, send_msg(g, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, send_msg(g2, NULL));
    dispose_pair(s_owner, g);
    TEST_ASSERT_EQUAL(ESP_OK, send_msg(g2, NULL));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_sends[1]));
    dispose_pair(two, g2);
    im_mock_wait_claw_tasks();
}
