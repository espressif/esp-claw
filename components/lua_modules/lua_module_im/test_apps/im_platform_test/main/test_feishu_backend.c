/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#define FEISHU_BACKEND_TEST 1
#include "test_feishu_api.c"
#include "claw_im_feishu.h"
#include "feishu_frame.h"
#include "feishu_internal.h"

static atomic_int s_create_count;
static atomic_int s_fail_create;
static atomic_int s_ws_created;
static atomic_int s_ws_destroyed;
static atomic_int s_active_ws;
static atomic_int s_heartbeat_count;
static atomic_int s_ack_good;
static atomic_int s_ack_bad;
static atomic_int s_feed;
static atomic_int s_text_events, s_button_events;
static atomic_int s_media_events;
static atomic_bool s_block_destroy;
static atomic_bool s_destroy_entered;
static atomic_bool s_fail_ws_start;
static atomic_bool s_block_inbound;
static atomic_bool s_inbound_entered;
static claw_im_feishu_handle_t s_current;
static char s_media_paths[2][256];

static bool feishu_task_gate(const claw_task_config_t *config, TaskHandle_t *out)
{
    TEST_ASSERT_TRUE(!out && config->stack_size >= 6144);
    if (atomic_fetch_add(&s_create_count, 1) + 1 == atomic_load(&s_fail_create)) {
        return false;
    }
    return true;
}

static void wait_count(atomic_int *value, int target)
{
    for (int i = 0; i < 6000 && atomic_load(value) < target; i++) {
        FEISHU_DELAY_MS(1);
    }
    TEST_ASSERT_TRUE(atomic_load(value) >= target);
}

static void wait_flag(atomic_bool *value)
{
    for (int i = 0; i < 6000 && !atomic_load(value); i++) {
        FEISHU_DELAY_MS(1);
    }
    TEST_ASSERT_TRUE(atomic_load(value));
}

/* Independent minimal protobuf fixture writer; production decoding/encoding uses the native codec. */
typedef struct {
    unsigned char *data;
    size_t length;
} fixture_t;

static void fixture_put(fixture_t *f, const void *data, size_t length)
{
    f->data = realloc(f->data, f->length + length);
    TEST_ASSERT_NOT_NULL(f->data);
    memcpy(f->data + f->length, data, length);
    f->length += length;
}

static void fixture_varint(fixture_t *f, uint64_t value)
{
    do {
        unsigned char b = (unsigned char)(value & 127);
        value >>= 7;
        if (value) {
            b |= 128;
        }
        fixture_put(f, &b, 1);
    } while (value);
}

static void fixture_field(fixture_t *f, unsigned number, const void *data, size_t length)
{
    fixture_varint(f, (number << 3) | 2);
    fixture_varint(f, length);
    fixture_put(f, data, length);
}

static void fixture_header(fixture_t *f, const char *key, const char *value)
{
    fixture_t entry = {0};
    fixture_field(&entry, 1, key, strlen(key));
    fixture_field(&entry, 2, value, strlen(value));
    fixture_field(f, 5, entry.data, entry.length);
    free(entry.data);
}

static fixture_t make_frame(const char *type, const char *id, int total, int sequence, const char *payload,
                            size_t length)
{
    fixture_t f = {0};
    fixture_varint(&f, 8);
    fixture_varint(&f, UINT64_MAX);
    fixture_varint(&f, 16);
    fixture_varint(&f, UINT64_C(9007199254740993));
    fixture_varint(&f, 24);
    fixture_varint(&f, 42);
    fixture_varint(&f, 32);
    fixture_varint(&f, !strcmp(type, "pong") ? 0 : 1);
    fixture_header(&f, "type", type);
    if (id) {
        char number[24];
        fixture_header(&f, "message_id", id);
        fixture_header(&f, "trace_id", "trace");
        snprintf(number, sizeof(number), "%d", total);
        fixture_header(&f, "sum", number);
        snprintf(number, sizeof(number), "%d", sequence);
        fixture_header(&f, "seq", number);
    }
    if (payload) {
        fixture_field(&f, 8, payload, length);
    }
    return f;
}

typedef struct {
    esp_websocket_client_config_t config;
    TaskHandle_t owner;
    im_mock_task_t task;
    bool started;
    atomic_bool stop;
    atomic_int pongs;
    esp_event_handler_t callback;
    void *ctx;
} feishu_ws_t;

static void deliver_frame(feishu_ws_t *c, const fixture_t *f, bool fragmented)
{
    if (!fragmented) {
        esp_websocket_event_data_t e = {
            .client = (esp_websocket_client_handle_t)c,
            .data_ptr = (const char *)f->data,
            .data_len = (int)f->length,
            .payload_len = (int)f->length,
            .fin = true,
            .op_code = 2,
        };
        c->callback(c->ctx, WEBSOCKET_EVENTS, WEBSOCKET_EVENT_DATA, &e);
        return;
    }
    size_t first = f->length / 2;
    /* First WebSocket frame is itself split across two SDK events; continuation completes the message. */
    esp_websocket_event_data_t e = {
        .client = (esp_websocket_client_handle_t)c,
        .data_ptr = (const char *)f->data,
        .data_len = 3,
        .payload_len = (int)first,
        .fin = false,
        .op_code = 2,
    };
    c->callback(c->ctx, WEBSOCKET_EVENTS, WEBSOCKET_EVENT_DATA, &e);
    e.data_ptr = (const char *)f->data + 3;
    e.data_len = (int)(first - 3);
    e.payload_offset = 3;
    c->callback(c->ctx, WEBSOCKET_EVENTS, WEBSOCKET_EVENT_DATA, &e);
    e.data_ptr = (const char *)f->data + first;
    e.data_len = (int)(f->length - first);
    e.payload_len = e.data_len;
    e.payload_offset = 0;
    e.fin = true;
    e.op_code = 0;
    c->callback(c->ctx, WEBSOCKET_EVENTS, WEBSOCKET_EVENT_DATA, &e);
}

static char *make_event_json(const char *id, bool post)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *head = cJSON_AddObjectToObject(root, "header");
    cJSON *event = cJSON_AddObjectToObject(root, "event");
    cJSON_AddStringToObject(head, "event_type", "im.message.receive_v1");
    cJSON *message = cJSON_AddObjectToObject(event, "message");
    cJSON *sender = cJSON_AddObjectToObject(event, "sender");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(sender, "sender_id"), "open_id", "ou_sender");
    cJSON_AddStringToObject(message, "chat_id", "oc_chat");
    cJSON_AddStringToObject(message, "chat_type", "p2p");
    cJSON_AddStringToObject(message, "message_id", id);
    cJSON_AddStringToObject(message, "message_type", post ? "post" : "text");
    cJSON_AddStringToObject(
        message, "content",
        post ? "{\"zh_cn\":{\"title\":\"Title\",\"content\":[[{\"tag\":\"text\",\"text\":\"body\","
        "\"style\":[\"bold\"]},{\"tag\":\"img\",\"image_key\":\"image-one\"},"
        "{\"tag\":\"img\",\"image_key\":\"image-two\"}]]}}" :
        "{\"text\":\"@_user_1 hello\"}");
    char *out = cJSON_PrintUnformatted(root);
    TEST_ASSERT_NOT_NULL(out);
    cJSON_Delete(root);
    return out;
}

static void feed_event(feishu_ws_t *c, const char *id, bool post, bool split)
{
    char *json = make_event_json(id, post);
    size_t length = strlen(json);
    if (split) {
        size_t midpoint = length / 2;
        fixture_t second = make_frame("event", id, 2, 1, json + midpoint, length - midpoint);
        fixture_t first = make_frame("event", id, 2, 0, json, midpoint);
        deliver_frame(c, &second, true);
        deliver_frame(c, &second, false);
        deliver_frame(c, &first, true);
        free(first.data);
        free(second.data);
    } else {
        fixture_t frame = make_frame("event", id, 1, 0, json, length);
        deliver_frame(c, &frame, true);
        free(frame.data);
    }
    free(json);
}

static void ws_sdk_task(void *ctx)
{
    feishu_ws_t *c = ctx;
    c->callback(c->ctx, WEBSOCKET_EVENTS, WEBSOCKET_EVENT_CONNECTED, NULL);
    while (!atomic_load(&c->stop)) {
        if (atomic_exchange(&c->pongs, 0)) {
            fixture_t pong = make_frame("pong", NULL, 1, 0, "{\"PingInterval\":1}", 18);
            deliver_frame(c, &pong, false);
            free(pong.data);
        }
        int command = atomic_exchange(&s_feed, 0);
        if (command == 1) {
            feed_event(c, "text-1", false, false);
            feed_event(c, "text-1", false, false);
        }
        if (command == 2) {
            feed_event(c, "post-1", true, true);
        }
        if (command == 3) {
            esp_websocket_event_data_t e = {
                .client = (esp_websocket_client_handle_t)c,
                .data_ptr = "broken",
                .data_len = 1,
                .payload_len = 4,
                .payload_offset = 1,
                .op_code = 2,
                .fin = true,
            };
            c->callback(c->ctx, WEBSOCKET_EVENTS, WEBSOCKET_EVENT_DATA, &e);
        }
        if (command == 4) {
            fixture_t f = make_frame("event", "bad-sum", 17, 0, "{}", 2);
            deliver_frame(c, &f, false);
            free(f.data);
        }
        if (command == 6) {
            const char *json = "{\"header\":{\"event_type\":\"card.action.trigger\",\"event_id\":\"card-1\"},"
                               "\"event\":{\"operator\":{\"open_id\":\"ou_sender\"},\"context\":{\"open_chat_id\":\"oc_group\",\"open_message_id\":\"om_card\"},"
                               "\"action\":{\"value\":{\"approval\":\"claw:n:00000001ffffffff\",\"direct\":false}}}}";
            fixture_t f = make_frame("event", "card", 1, 0, json, strlen(json));
            deliver_frame(c, &f, false);
            free(f.data);
        }
        if (command == 5) {
            for (int i = 0; i < 20; i++) {
                char id[24];
                snprintf(id, sizeof(id), "queued-%d", i);
                feed_event(c, id, false, false);
                FEISHU_DELAY_MS(30);
            }
        }
        FEISHU_DELAY_MS(1);
    }
    c->callback(c->ctx, WEBSOCKET_EVENTS, WEBSOCKET_EVENT_DISCONNECTED, NULL);
}

static esp_websocket_client_handle_t feishu_ws_init(const esp_websocket_client_config_t *config)
{
    TEST_ASSERT_TRUE(config->disable_auto_reconnect && config->crt_bundle_attach &&
                     config->network_timeout_ms <= 2000);
    TEST_ASSERT_NOT_NULL(strstr(config->uri, "wss://feishu.test/"));
    feishu_ws_t *c = im_mock_real_malloc(sizeof(*c));
    TEST_ASSERT_NOT_NULL(c);
    memset(c, 0, sizeof(*c));
    c->config = *config;
    c->owner = xTaskGetCurrentTaskHandle();
    atomic_init(&c->stop, false);
    atomic_init(&c->pongs, 0);
    atomic_fetch_add(&s_ws_created, 1);
    atomic_fetch_add(&s_active_ws, 1);
    return (esp_websocket_client_handle_t)c;
}

static esp_err_t feishu_ws_register_events(esp_websocket_client_handle_t handle, esp_websocket_event_id_t event,
                                           esp_event_handler_t callback, void *ctx)
{
    feishu_ws_t *c = (feishu_ws_t *)handle;
    TEST_ASSERT_TRUE(c->owner == xTaskGetCurrentTaskHandle() && event == WEBSOCKET_EVENT_ANY);
    c->callback = callback;
    c->ctx = ctx;
    return ESP_OK;
}

static esp_err_t feishu_ws_start(esp_websocket_client_handle_t handle)
{
    feishu_ws_t *c = (feishu_ws_t *)handle;
    TEST_ASSERT_TRUE(c->owner == xTaskGetCurrentTaskHandle());
    if (atomic_load(&s_fail_ws_start)) {
        return ESP_FAIL;
    }
    im_mock_task_start(&c->task, ws_sdk_task, c);
    c->started = true;
    return ESP_OK;
}

static int feishu_ws_send_bin(esp_websocket_client_handle_t handle, const char *bytes, int length, TickType_t wait)
{
    (void)wait;
    feishu_ws_t *c = (feishu_ws_t *)handle;
    TEST_ASSERT_TRUE(c->owner == xTaskGetCurrentTaskHandle());
    claw_im_feishu_frame_handle_t frame = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t) {
        (const uint8_t *)bytes, (size_t)length
    }, &frame));
    claw_im_feishu_frame_info_t info;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_get_info(frame, &info));
    char type[24];
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_get_header(frame, "type", type, sizeof(type)));
    if (!strcmp(type, "ping")) {
        atomic_fetch_add(&s_heartbeat_count, 1);
        atomic_fetch_add(&c->pongs, 1);
    } else {
        TEST_ASSERT_TRUE(info.sequence == UINT64_MAX && info.log_id == UINT64_C(9007199254740993));
        cJSON *ack = cJSON_ParseWithLength((const char *)info.payload, info.payload_length);
        TEST_ASSERT_NOT_NULL(ack);
        cJSON *code = cJSON_GetObjectItem(ack, "code");
        TEST_ASSERT_TRUE(cJSON_IsNumber(code));
        if (code->valueint == 200) {
            atomic_fetch_add(&s_ack_good, 1);
        } else {
            TEST_ASSERT_EQUAL(500, code->valueint);
            atomic_fetch_add(&s_ack_bad, 1);
        }
        cJSON_Delete(ack);
    }
    claw_im_feishu_frame_delete(frame);
    return length;
}

static esp_err_t feishu_ws_destroy(esp_websocket_client_handle_t handle)
{
    feishu_ws_t *c = (feishu_ws_t *)handle;
    TEST_ASSERT_TRUE(c->owner == xTaskGetCurrentTaskHandle());
    atomic_store(&s_destroy_entered, true);
    while (atomic_load(&s_block_destroy)) {
        FEISHU_DELAY_MS(1);
    }
    atomic_store(&c->stop, true);
    if (c->started) {
        im_mock_task_join(&c->task);
    }
    im_mock_real_free(c);
    atomic_fetch_sub(&s_active_ws, 1);
    atomic_fetch_add(&s_ws_destroyed, 1);
    return ESP_OK;
}

static const im_ws_mock_ops_t s_feishu_ws_ops = {
    .init = feishu_ws_init,
    .register_events = feishu_ws_register_events,
    .start = feishu_ws_start,
    .send_bin = feishu_ws_send_bin,
    .destroy = feishu_ws_destroy,
};

static esp_err_t feishu_inbound(const claw_im_gateway_inbound_event_t *event, void *ctx)
{
    (void)ctx;
    TEST_ASSERT_EQUAL_STRING("feishu", event->channel);
    if (!strcmp(event->event_type, CLAW_IM_APPROVAL_EVENT)) {
        TEST_ASSERT_EQUAL_STRING("oc_group", event->chat_id);
        TEST_ASSERT_EQUAL_STRING("ou_sender", event->sender_id);
        TEST_ASSERT_EQUAL_STRING("claw:n:00000001ffffffff", event->text);
        atomic_fetch_add(&s_button_events, 1);
        return ESP_OK;
    }
    TEST_ASSERT_EQUAL_STRING("ou_sender", event->chat_id);
    /* Must not wait on this borrowed callback. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_feishu_stop(s_current, 0));
    if (!strcmp(event->event_type, "message")) {
        if (!strcmp(event->message_id, "post-1")) {
            TEST_ASSERT_TRUE(strstr(event->text, "**Title**") && strstr(event->text, "**body**"));
        } else {
            TEST_ASSERT_EQUAL_STRING("hello", event->text);
        }
        atomic_fetch_add(&s_text_events, 1);
        atomic_store(&s_inbound_entered, true);
        while (atomic_load(&s_block_inbound)) {
            FEISHU_DELAY_MS(1);
        }
    } else {
        cJSON *payload = cJSON_Parse(event->payload_json);
        TEST_ASSERT_NOT_NULL(payload);
        const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "saved_path"));
        TEST_ASSERT_NOT_NULL(path);
        int index = atomic_load(&s_media_events);
        TEST_ASSERT_TRUE(index < 2);
        strcpy(s_media_paths[index], path);
        FILE *file = fopen(path, "rb");
        TEST_ASSERT_NOT_NULL(file);
        char content[32] = {0};
        TEST_ASSERT_EQUAL(14, fread(content, 1, sizeof(content), file));
        fclose(file);
        TEST_ASSERT_EQUAL_STRING("fake png bytes", content);
        cJSON_Delete(payload);
        atomic_fetch_add(&s_media_events, 1);
    }
    return ESP_OK;
}

static void test_post_parser(void)
{
    cJSON *root = cJSON_Parse(
                      "{\"content\":[[{\"tag\":\"text\",\"text\":\"styled\",\"style\":[\"bold\",\"italic\","
                      "\"codeInline\"]},{\"tag\":\"a\",\"text\":\"link\",\"href\":\"https://example.test/"
                      "\"},{\"tag\":\"code_block\",\"text\":\"a = 1\",\"language\":\"lua\"}]]}");
    TEST_ASSERT_NOT_NULL(root);
    feishu_post_t *post = im_mock_real_malloc(sizeof(*post));
    TEST_ASSERT_NOT_NULL(post);
    memset(post, 0, sizeof(*post));
    TEST_ASSERT_EQUAL(ESP_OK, feishu_post_parse(root, post));
    TEST_ASSERT_NOT_NULL(strstr(post->text, "***`styled`***"));
    TEST_ASSERT_NOT_NULL(strstr(post->text, "[link](https://example.test/)"));
    free(post->text);
    post->text = NULL;

    bool passed = false;
    for (int budget = 0; budget < 20; budget++) {
        im_mock_alloc_start_budget(budget);
        esp_err_t err = feishu_post_parse(root, post);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_TRUE(err == ESP_ERR_NO_MEM && !post->text && !post->attachment_count);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            free(post->text);
            post->text = NULL;
            passed = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(passed);
    cJSON_Delete(root);

    root = cJSON_CreateObject();
    cJSON *content = cJSON_AddArrayToObject(root, "content");
    cJSON *line = cJSON_CreateArray();
    TEST_ASSERT_TRUE(cJSON_AddItemToArray(content, line));
    for (unsigned i = 0; i < 17; i++) {
        cJSON *item = cJSON_CreateObject();
        TEST_ASSERT_TRUE(cJSON_AddItemToArray(line, item));
        char key[24];
        snprintf(key, sizeof(key), "image-%u", i);
        TEST_ASSERT_TRUE(cJSON_AddStringToObject(item, "tag", "img") &&
                         cJSON_AddStringToObject(item, "image_key", key));
    }
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, feishu_post_parse(root, post));
    TEST_ASSERT_TRUE(!post->text && !post->attachment_count);
    cJSON_Delete(root);
    im_mock_real_free(post);
}

TEST_CASE("feishu backend websocket framing, lifecycle, inbound queue and OOM", "[im_platform][feishu_backend]")
{
    s_data_root = claw_test_runner_root();
    atomic_store(&s_random_seq, 1);
    atomic_store(&s_active_http, 0);
    atomic_store(&s_tokens, 0);
    atomic_store(&s_block_token, false);
    atomic_store(&s_token_entered, false);
    reset_feishu_api_state(GOOD);

    atomic_store(&s_create_count, 0);
    atomic_store(&s_fail_create, 0);
    atomic_store(&s_ws_created, 0);
    atomic_store(&s_ws_destroyed, 0);
    atomic_store(&s_active_ws, 0);
    atomic_store(&s_heartbeat_count, 0);
    atomic_store(&s_ack_good, 0);
    atomic_store(&s_ack_bad, 0);
    atomic_store(&s_feed, 0);
    atomic_store(&s_text_events, 0);
    atomic_store(&s_media_events, 0);
    atomic_store(&s_block_destroy, false);
    atomic_store(&s_destroy_entered, false);
    atomic_store(&s_fail_ws_start, false);
    atomic_store(&s_block_inbound, false);
    atomic_store(&s_inbound_entered, false);
    s_current = NULL;
    memset(s_media_paths, 0, sizeof(s_media_paths));

    im_mock_set_paths_root(s_data_root);
    im_mock_set_err_name_fn(feishu_err_name);
    im_mock_set_time_fn(feishu_time);
    im_mock_set_random_fn(feishu_random);
    im_mock_set_http_ops(&s_feishu_http_ops);
    im_mock_set_ws_ops(&s_feishu_ws_ops);
    im_mock_set_task_gate(feishu_task_gate);

    test_post_parser();

    claw_im_gateway_handle_t gateway = NULL;
    claw_im_gateway_config_t gateway_config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    gateway_config.inbound_handler = feishu_inbound;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&gateway_config, &gateway));

    claw_im_feishu_config_t config = {
        .gateway = gateway,
        .app_id = "one",
        .app_secret = "secret",
        .storage_root_dir = s_data_root,
        .enable_inbound_attachments = true,
        .max_inbound_file_bytes = 2 * 1024 * 1024,
    };
    bool created = false;
    for (int budget = 0; budget < 80; budget++) {
        im_mock_alloc_start_budget(budget);
        esp_err_t err = claw_im_feishu_create(&config, &s_current);
        im_mock_alloc_set_budget(-1);
        if (err == ESP_OK) {
            TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_delete(s_current));
            s_current = NULL;
            created = true;
            break;
        }
        TEST_ASSERT_TRUE(!s_current && err == ESP_ERR_NO_MEM);
    }
    TEST_ASSERT_TRUE(created);

    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_create(&config, &s_current));
    atomic_store(&s_fail_create, 2);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_feishu_start(s_current));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_feishu_start(s_current));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_stop(s_current, 2000));
    im_mock_wait_claw_tasks();

    atomic_store(&s_fail_create, 0);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_start(s_current));
    wait_count(&s_heartbeat_count, 1);

    const claw_im_gateway_control_t control = {.stop_requested = feishu_stop, .ctx = &s_cancelled};
    claw_im_gateway_message_t outgoing = {
        .channel = "feishu",
        .chat_id = "ou_one",
        .message = "hello",
        .control = &control,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(gateway, &outgoing));
    atomic_store(&s_cancelled, true);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_gateway_send_message(gateway, &outgoing));
    atomic_store(&s_cancelled, false);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_feishu_set_credentials(s_current, "two", "secret"));

    atomic_store(&s_feed, 1);
    wait_count(&s_text_events, 1);
    wait_count(&s_ack_good, 2);
    FEISHU_DELAY_MS(50);
    TEST_ASSERT_EQUAL(1, atomic_load(&s_text_events));

    atomic_store(&s_button_events, 0);
    atomic_store(&s_feed, 6);
    wait_count(&s_button_events, 1);
    atomic_store(&s_feed, 2);
    wait_count(&s_media_events, 2);
    TEST_ASSERT_TRUE(strcmp(s_media_paths[0], s_media_paths[1]) != 0);

    int connections = atomic_load(&s_ws_created);
    atomic_store(&s_feed, 3);
    wait_count(&s_ws_created, connections + 1);
    connections = atomic_load(&s_ws_created);
    atomic_store(&s_feed, 4);
    wait_count(&s_ws_created, connections + 1);

    atomic_store(&s_block_inbound, true);
    atomic_store(&s_inbound_entered, false);
    atomic_store(&s_feed, 5);
    wait_flag(&s_inbound_entered);
    int heartbeat = atomic_load(&s_heartbeat_count);
    wait_count(&s_ack_bad, 1);
    wait_count(&s_heartbeat_count, heartbeat + 1);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_feishu_stop(s_current, 10));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_feishu_delete(s_current));
    atomic_store(&s_block_inbound, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_stop(s_current, 3000));
    im_mock_wait_claw_tasks();

    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_set_credentials(s_current, "two", "secret"));
    atomic_store(&s_destroy_entered, false);
    atomic_store(&s_block_destroy, true);
    connections = atomic_load(&s_ws_created);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_start(s_current));
    wait_count(&s_ws_created, connections + 1);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_feishu_stop(s_current, 10));
    wait_flag(&s_destroy_entered);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_feishu_start(s_current));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_feishu_delete(s_current));
    atomic_store(&s_block_destroy, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_stop(s_current, 3000));
    im_mock_wait_claw_tasks();

    atomic_store(&s_fail_ws_start, true);
    connections = atomic_load(&s_ws_destroyed);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_start(s_current));
    wait_count(&s_ws_destroyed, connections + 1);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_stop(s_current, 3000));
    im_mock_wait_claw_tasks();

    atomic_store(&s_fail_ws_start, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_delete(s_current));
    s_current = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(gateway, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(gateway));

    /* Separate backends retain separate queues, token caches and SDK clients. */
    claw_im_gateway_handle_t first = NULL;
    claw_im_gateway_handle_t second = NULL;
    claw_im_feishu_handle_t one = NULL;
    claw_im_feishu_handle_t two = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &first));
    TEST_ASSERT_EQUAL(ESP_OK,
                      claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &second));
    config.gateway = first;
    config.app_id = "one";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_create(&config, &one));
    config.gateway = second;
    config.app_id = "two";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_create(&config, &two));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_start(one));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_start(two));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(first, &(claw_im_gateway_message_t) {
        .channel = "feishu",
        .chat_id = "ou_one",
        .message = "one",
    }));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(second, &(claw_im_gateway_message_t) {
        .channel = "feishu",
        .chat_id = "oc_two",
        .message = "two",
    }));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_stop(one, 3000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_delete(one));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(second, &(claw_im_gateway_message_t) {
        .channel = "feishu",
        .chat_id = "oc_two",
        .message = "still two",
    }));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_stop(two, 3000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_delete(two));
    im_mock_wait_claw_tasks();

    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(first, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(first));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(second, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(second));
    TEST_ASSERT_TRUE(!atomic_load(&s_active_http) && !atomic_load(&s_active_ws));
}
