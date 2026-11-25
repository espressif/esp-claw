/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#define FEISHU_BACKEND_TEST 1
#include "test_feishu_api.c"
#include "claw_im_feishu.h"
#include "feishu_frame.h"
#include "claw_task.h"
#include "esp_websocket_client.h"
#include "../src/feishu_internal.h"
static pthread_t workers[128];
static unsigned worker_count;
static atomic_int create_count, fail_create, ws_created, ws_destroyed, active_ws, heartbeat_count, ack_good, ack_bad;
static atomic_int feed, text_events, media_events;
static atomic_bool block_destroy, destroy_entered, fail_ws_start, block_inbound, inbound_entered;
static claw_im_feishu_handle_t current;
static char media_paths[2][256];
typedef struct {
    TaskFunction_t fn;
    void *arg;
} worker_t;
static void *worker(void *arg)
{
    worker_t w = *(worker_t *)arg;
    free(arg);
    w.fn(w.arg);
    return NULL;
}

BaseType_t claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    assert(!out && config->stack_size >= 6144);
    if (atomic_fetch_add(&create_count, 1) + 1 == atomic_load(&fail_create)) {
        return 0;
    }
    worker_t *w = malloc(sizeof(*w));
    assert(w);
    *w = (worker_t) {
        fn, arg
    };
    assert(worker_count < 128 && !pthread_create(&workers[worker_count++], NULL, worker, w));
    return pdPASS;
}

void claw_task_delete(TaskHandle_t task)
{
    assert(!task);
    pthread_exit(NULL);
}

static void join_workers(void)
{
    for (unsigned i = 0; i < worker_count; i++) {
        assert(!pthread_join(workers[i], NULL));
    }
    worker_count = 0;
}

static void wait_count(atomic_int *value, int target)
{
    for (int i = 0; i < 6000 && atomic_load(value) < target; i++) {
        usleep(1000);
    }
    assert(atomic_load(value) >= target);
}

static void wait_flag(atomic_bool *value)
{
    for (int i = 0; i < 6000 && !atomic_load(value); i++) {
        usleep(1000);
    }
    assert(atomic_load(value));
}

// Independent minimal protobuf fixture writer; production decoding/encoding uses the native codec.
typedef struct {
    unsigned char *data;
    size_t length;
} fixture_t;
static void put(fixture_t *f, const void *data, size_t length)
{
    f->data = realloc(f->data, f->length + length);
    assert(f->data);
    memcpy(f->data + f->length, data, length);
    f->length += length;
}

static void varint(fixture_t *f, uint64_t value)
{
    do {
        unsigned char b = value & 127;
        value >>= 7;
        if (value) {
            b |= 128;
        }
        put(f, &b, 1);
    } while (value);
}

static void field(fixture_t *f, unsigned number, const void *data, size_t length)
{
    varint(f, (number << 3) | 2);
    varint(f, length);
    put(f, data, length);
}

static void header(fixture_t *f, const char *key, const char *value)
{
    fixture_t entry = {0};
    field(&entry, 1, key, strlen(key));
    field(&entry, 2, value, strlen(value));
    field(f, 5, entry.data, entry.length);
    free(entry.data);
}

static fixture_t make_frame(const char *type, const char *id, int total, int sequence, const char *payload,
                            size_t length)
{
    fixture_t f = {0};
    varint(&f, 8);
    varint(&f, UINT64_MAX);
    varint(&f, 16);
    varint(&f, UINT64_C(9007199254740993));
    varint(&f, 24);
    varint(&f, 42);
    varint(&f, 32);
    varint(&f, !strcmp(type, "pong") ? 0 : 1);
    header(&f, "type", type);
    if (id) {
        char number[24];
        header(&f, "message_id", id);
        header(&f, "trace_id", "trace");
        snprintf(number, sizeof(number), "%d", total);
        header(&f, "sum", number);
        snprintf(number, sizeof(number), "%d", sequence);
        header(&f, "seq", number);
    }
    if (payload) {
        field(&f, 8, payload, length);
    }
    return f;
}

struct host_ws_t {
    esp_websocket_client_config_t config;
    pthread_t owner, thread;
    bool started;
    atomic_bool stop;
    atomic_int pongs;
    void (*callback)(void *, esp_event_base_t, int32_t, void *);
    void *ctx;
};
static void deliver(esp_websocket_client_handle_t c, const fixture_t *f, bool fragmented)
{
    if (!fragmented) {
        esp_websocket_event_data_t e = {.client = c,
                                        .data_ptr = (const char *)f->data,
                                        .data_len = (int)f->length,
                                        .payload_len = (int)f->length,
                                        .fin = true,
                                        .op_code = 2
                                       };
        c->callback(c->ctx, "ws", WEBSOCKET_EVENT_DATA, &e);
        return;
    }
    size_t first = f->length / 2;
    // First WebSocket frame is itself split across two SDK events; continuation completes the message.
    esp_websocket_event_data_t e = {.client = c,
                                    .data_ptr = (const char *)f->data,
                                    .data_len = 3,
                                    .payload_len = (int)first,
                                    .fin = false,
                                    .op_code = 2
                                   };
    c->callback(c->ctx, "ws", WEBSOCKET_EVENT_DATA, &e);
    e.data_ptr = (const char *)f->data + 3;
    e.data_len = first - 3;
    e.payload_offset = 3;
    c->callback(c->ctx, "ws", WEBSOCKET_EVENT_DATA, &e);
    e.data_ptr = (const char *)f->data + first;
    e.data_len = f->length - first;
    e.payload_len = e.data_len;
    e.payload_offset = 0;
    e.fin = true;
    e.op_code = 0;
    c->callback(c->ctx, "ws", WEBSOCKET_EVENT_DATA, &e);
}

static char *event_json(const char *id, bool post)
{
    cJSON *root = cJSON_CreateObject(), *head = cJSON_AddObjectToObject(root, "header"),
           *event = cJSON_AddObjectToObject(root, "event");
    cJSON_AddStringToObject(head, "event_type", "im.message.receive_v1");
    cJSON *message = cJSON_AddObjectToObject(event, "message"), *sender = cJSON_AddObjectToObject(event, "sender");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(sender, "sender_id"), "open_id", "ou_sender");
    cJSON_AddStringToObject(message, "chat_id", "oc_chat");
    cJSON_AddStringToObject(message, "chat_type", "p2p");
    cJSON_AddStringToObject(message, "message_id", id);
    cJSON_AddStringToObject(message, "message_type", post ? "post" : "text");
    cJSON_AddStringToObject(
        message, "content",
        post ? "{\"zh_cn\":{\"title\":\"Title\",\"content\":[[{\"tag\":\"text\",\"text\":\"body\",\"style\":[\"bold\"]}"
        ",{\"tag\":\"img\",\"image_key\":\"image-one\"},{\"tag\":\"img\",\"image_key\":\"image-two\"}]]}}"
        : "{\"text\":\"@_user_1 hello\"}");
    char *out = cJSON_PrintUnformatted(root);
    assert(out);
    cJSON_Delete(root);
    return out;
}

static void feed_event(esp_websocket_client_handle_t c, const char *id, bool post, bool split)
{
    char *json = event_json(id, post);
    size_t length = strlen(json);
    if (split) {
        size_t midpoint = length / 2;
        fixture_t second = make_frame("event", id, 2, 1, json + midpoint, length - midpoint);
        fixture_t first = make_frame("event", id, 2, 0, json, midpoint);
        deliver(c, &second, true);
        deliver(c, &second, false);
        deliver(c, &first, true);
        free(first.data);
        free(second.data);
    } else {
        fixture_t frame = make_frame("event", id, 1, 0, json, length);
        deliver(c, &frame, true);
        free(frame.data);
    }
    free(json);
}

static void *sdk_thread(void *ctx)
{
    esp_websocket_client_handle_t c = ctx;
    c->callback(c->ctx, "ws", WEBSOCKET_EVENT_CONNECTED, NULL);
    while (!atomic_load(&c->stop)) {
        if (atomic_exchange(&c->pongs, 0)) {
            fixture_t pong = make_frame("pong", NULL, 1, 0, "{\"PingInterval\":1}", 18);
            deliver(c, &pong, false);
            free(pong.data);
        }
        int command = atomic_exchange(&feed, 0);
        if (command == 1) {
            feed_event(c, "text-1", false, false);
            feed_event(c, "text-1", false, false);
        }
        if (command == 2) {
            feed_event(c, "post-1", true, true);
        }
        if (command == 3) {
            esp_websocket_event_data_t e = {.client = c,
                                            .data_ptr = "broken",
                                            .data_len = 1,
                                            .payload_len = 4,
                                            .payload_offset = 1,
                                            .op_code = 2,
                                            .fin = true
                                           };
            c->callback(c->ctx, "ws", WEBSOCKET_EVENT_DATA, &e);
        }
        if (command == 4) {
            fixture_t f = make_frame("event", "bad-sum", 17, 0, "{}", 2);
            deliver(c, &f, false);
            free(f.data);
        }
        if (command == 5) {
            for (int i = 0; i < 20; i++) {
                char id[24];
                snprintf(id, sizeof(id), "queued-%d", i);
                feed_event(c, id, false, false);
                usleep(30000);
            }
        }
        usleep(1000);
    }
    c->callback(c->ctx, "ws", WEBSOCKET_EVENT_DISCONNECTED, NULL);
    return NULL;
}

esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t *config)
{
    assert(config->disable_auto_reconnect && config->crt_bundle_attach && config->network_timeout_ms <= 2000);
    assert(strstr(config->uri, "wss://feishu.test/"));
    esp_websocket_client_handle_t c = calloc(1, sizeof(*c));
    assert(c);
    c->config = *config;
    c->owner = pthread_self();
    atomic_init(&c->stop, false);
    atomic_init(&c->pongs, 0);
    atomic_fetch_add(&ws_created, 1);
    atomic_fetch_add(&active_ws, 1);
    return c;
}

esp_err_t esp_websocket_register_events(esp_websocket_client_handle_t c, int event,
                                        void (*callback)(void *, esp_event_base_t, int32_t, void *), void *ctx)
{
    assert(pthread_equal(c->owner, pthread_self()) && event == WEBSOCKET_EVENT_ANY);
    c->callback = callback;
    c->ctx = ctx;
    return ESP_OK;
}

esp_err_t esp_websocket_client_start(esp_websocket_client_handle_t c)
{
    assert(pthread_equal(c->owner, pthread_self()));
    if (atomic_load(&fail_ws_start)) {
        return ESP_FAIL;
    }
    assert(!pthread_create(&c->thread, NULL, sdk_thread, c));
    c->started = true;
    return ESP_OK;
}

int esp_websocket_client_send_bin(esp_websocket_client_handle_t c, const char *bytes, int length, TickType_t wait)
{
    (void)wait;
    assert(pthread_equal(c->owner, pthread_self()));
    claw_im_feishu_frame_handle_t frame = NULL;
    assert(claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t) {
        (const uint8_t *)bytes, (size_t)length
    },
    &frame) == ESP_OK);
    claw_im_feishu_frame_info_t info;
    assert(claw_im_feishu_frame_get_info(frame, &info) == ESP_OK);
    char type[24];
    assert(claw_im_feishu_frame_get_header(frame, "type", type, sizeof(type)) == ESP_OK);
    if (!strcmp(type, "ping")) {
        atomic_fetch_add(&heartbeat_count, 1);
        atomic_fetch_add(&c->pongs, 1);
    } else {
        assert(info.sequence == UINT64_MAX && info.log_id == UINT64_C(9007199254740993));
        cJSON *ack = cJSON_ParseWithLength((const char *)info.payload, info.payload_length);
        assert(ack);
        cJSON *code = cJSON_GetObjectItem(ack, "code");
        assert(cJSON_IsNumber(code));
        if (code->valueint == 200) {
            atomic_fetch_add(&ack_good, 1);
        } else {
            assert(code->valueint == 500);
            atomic_fetch_add(&ack_bad, 1);
        }
        cJSON_Delete(ack);
    }
    claw_im_feishu_frame_delete(frame);
    return length;
}

esp_err_t esp_websocket_client_destroy(esp_websocket_client_handle_t c)
{
    assert(pthread_equal(c->owner, pthread_self()));
    atomic_store(&destroy_entered, true);
    while (atomic_load(&block_destroy)) {
        usleep(1000);
    }
    atomic_store(&c->stop, true);
    if (c->started) {
        assert(!pthread_join(c->thread, NULL));
    }
    free(c);
    atomic_fetch_sub(&active_ws, 1);
    atomic_fetch_add(&ws_destroyed, 1);
    return ESP_OK;
}

static esp_err_t inbound(const claw_im_gateway_inbound_event_t *event, void *ctx)
{
    (void)ctx;
    assert(!strcmp(event->channel, "feishu") && !strcmp(event->chat_id, "ou_sender"));
    assert(claw_im_feishu_stop(current, 0) == ESP_ERR_INVALID_STATE); // Must not wait on this borrowed callback.
    if (!strcmp(event->event_type, "message")) {
        if (!strcmp(event->message_id, "post-1")) {
            assert(strstr(event->text, "**Title**") && strstr(event->text, "**body**"));
        } else {
            assert(!strcmp(event->text, "hello"));
        }
        atomic_fetch_add(&text_events, 1);
        atomic_store(&inbound_entered, true);
        while (atomic_load(&block_inbound)) {
            usleep(1000);
        }
    } else {
        cJSON *payload = cJSON_Parse(event->payload_json);
        assert(payload);
        const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "saved_path"));
        assert(path);
        int index = atomic_load(&media_events);
        assert(index < 2);
        strcpy(media_paths[index], path);
        FILE *file = fopen(path, "rb");
        assert(file);
        char content[32] = {0};
        assert(fread(content, 1, sizeof(content), file) == 14);
        fclose(file);
        assert(!strcmp(content, "fake png bytes"));
        cJSON_Delete(payload);
        atomic_fetch_add(&media_events, 1);
    }
    return ESP_OK;
}

static void test_post(void)
{
    cJSON *root = cJSON_Parse("{\"content\":[[{\"tag\":\"text\",\"text\":\"styled\",\"style\":[\"bold\",\"italic\","
                              "\"codeInline\"]},{\"tag\":\"a\",\"text\":\"link\",\"href\":\"https://example.test/"
                              "\"},{\"tag\":\"code_block\",\"text\":\"a = 1\",\"language\":\"lua\"}]]}");
    assert(root);
    feishu_post_t *post = calloc(1, sizeof(*post));
    assert(post);
    assert(feishu_post_parse(root, post) == ESP_OK && strstr(post->text, "***`styled`***") &&
           strstr(post->text, "[link](https://example.test/)"));
    free(post->text);
    bool passed = false;
    for (int budget = 0; budget < 20; budget++) {
        allocation_budget = budget;
        allocation_failed = false;
        esp_err_t err = feishu_post_parse(root, post);
        allocation_budget = -1;
        if (allocation_failed) {
            assert(err == ESP_ERR_NO_MEM && !post->text && !post->attachment_count);
        } else {
            assert(err == ESP_OK);
            free(post->text);
            passed = true;
            break;
        }
    }
    assert(passed);
    cJSON_Delete(root);
    root = cJSON_CreateObject();
    cJSON *content = cJSON_AddArrayToObject(root, "content"), *line = cJSON_CreateArray();
    assert(cJSON_AddItemToArray(content, line));
    for (int i = 0; i < 17; i++) {
        cJSON *item = cJSON_CreateObject();
        assert(cJSON_AddItemToArray(line, item));
        char key[16];
        snprintf(key, sizeof(key), "image-%d", i);
        assert(cJSON_AddStringToObject(item, "tag", "img") && cJSON_AddStringToObject(item, "image_key", key));
    }
    assert(feishu_post_parse(root, post) == ESP_ERR_INVALID_SIZE && !post->text && !post->attachment_count);
    cJSON_Delete(root);
    free(post);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    data_root = argv[1];
    reset(GOOD);
    test_post();
    claw_im_gateway_handle_t gateway = NULL;
    claw_im_gateway_config_t gateway_config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    gateway_config.inbound_handler = inbound;
    assert(claw_im_gateway_create(&gateway_config, &gateway) == ESP_OK);
    claw_im_feishu_config_t config = {.gateway = gateway,
                                      .app_id = "one",
                                      .app_secret = "secret",
                                      .storage_root_dir = data_root,
                                      .enable_inbound_attachments = true,
                                      .max_inbound_file_bytes = 2 * 1024 * 1024
                                     };
    bool created = false;
    for (int budget = 0; budget < 80; budget++) {
        allocation_budget = budget;
        allocation_failed = false;
        esp_err_t err = claw_im_feishu_create(&config, &current);
        allocation_budget = -1;
        if (err == ESP_OK) {
            assert(claw_im_feishu_delete(current) == ESP_OK);
            created = true;
            break;
        }
        assert(!current && err == ESP_ERR_NO_MEM);
    }
    assert(created);
    assert(claw_im_feishu_create(&config, &current) == ESP_OK);
    atomic_store(&fail_create, 2);
    assert(claw_im_feishu_start(current) == ESP_ERR_NO_MEM);
    assert(claw_im_feishu_start(current) == ESP_ERR_INVALID_STATE);
    assert(claw_im_feishu_stop(current, 2000) == ESP_OK);
    join_workers();
    atomic_store(&fail_create, 0);
    assert(claw_im_feishu_start(current) == ESP_OK);
    wait_count(&heartbeat_count, 1);
    const claw_im_gateway_control_t control = {.stop_requested = stop, .ctx = &cancelled};
    claw_im_gateway_message_t outgoing = {
        .channel = "feishu", .chat_id = "ou_one", .message = "hello", .control = &control
    };
    assert(claw_im_gateway_send_message(gateway, &outgoing) == ESP_OK);
    atomic_store(&cancelled, true);
    assert(claw_im_gateway_send_message(gateway, &outgoing) == CLAW_IM_ERR_CANCELLED);
    atomic_store(&cancelled, false);
    assert(claw_im_feishu_set_credentials(current, "two", "secret") == ESP_ERR_INVALID_STATE);
    atomic_store(&feed, 1);
    wait_count(&text_events, 1);
    wait_count(&ack_good, 2);
    usleep(50000);
    assert(atomic_load(&text_events) == 1);
    atomic_store(&feed, 2);
    wait_count(&media_events, 2);
    assert(strcmp(media_paths[0], media_paths[1]));
    int connections = atomic_load(&ws_created);
    atomic_store(&feed, 3);
    wait_count(&ws_created, connections + 1);
    connections = atomic_load(&ws_created);
    atomic_store(&feed, 4);
    wait_count(&ws_created, connections + 1);
    atomic_store(&block_inbound, true);
    atomic_store(&inbound_entered, false);
    atomic_store(&feed, 5);
    wait_flag(&inbound_entered);
    int heartbeat = atomic_load(&heartbeat_count);
    wait_count(&ack_bad, 1);
    wait_count(&heartbeat_count, heartbeat + 1);
    assert(claw_im_feishu_stop(current, 10) == ESP_ERR_TIMEOUT);
    assert(claw_im_feishu_delete(current) == ESP_ERR_INVALID_STATE);
    atomic_store(&block_inbound, false);
    assert(claw_im_feishu_stop(current, 3000) == ESP_OK);
    join_workers();
    assert(claw_im_feishu_set_credentials(current, "two", "secret") == ESP_OK);
    atomic_store(&destroy_entered, false);
    atomic_store(&block_destroy, true);
    connections = atomic_load(&ws_created);
    assert(claw_im_feishu_start(current) == ESP_OK);
    wait_count(&ws_created, connections + 1);
    assert(claw_im_feishu_stop(current, 10) == ESP_ERR_TIMEOUT);
    wait_flag(&destroy_entered);
    assert(claw_im_feishu_start(current) == ESP_ERR_INVALID_STATE &&
           claw_im_feishu_delete(current) == ESP_ERR_INVALID_STATE);
    atomic_store(&block_destroy, false);
    assert(claw_im_feishu_stop(current, 3000) == ESP_OK);
    join_workers();
    atomic_store(&fail_ws_start, true);
    connections = atomic_load(&ws_destroyed);
    assert(claw_im_feishu_start(current) == ESP_OK);
    wait_count(&ws_destroyed, connections + 1);
    assert(claw_im_feishu_stop(current, 3000) == ESP_OK);
    join_workers();
    atomic_store(&fail_ws_start, false);
    assert(claw_im_feishu_delete(current) == ESP_OK);
    assert(claw_im_gateway_stop(gateway, 0) == ESP_OK);
    assert(claw_im_gateway_delete(gateway) == ESP_OK);
    // Separate backends retain separate queues, token caches and SDK clients.
    claw_im_gateway_handle_t first = NULL, second = NULL;
    claw_im_feishu_handle_t one = NULL, two = NULL;
    assert(claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &first) == ESP_OK);
    assert(claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &second) == ESP_OK);
    config.gateway = first;
    config.app_id = "one";
    assert(claw_im_feishu_create(&config, &one) == ESP_OK);
    config.gateway = second;
    config.app_id = "two";
    assert(claw_im_feishu_create(&config, &two) == ESP_OK);
    assert(claw_im_feishu_start(one) == ESP_OK && claw_im_feishu_start(two) == ESP_OK);
    assert(claw_im_gateway_send_message(
    first, &(claw_im_gateway_message_t) {
        .channel = "feishu", .chat_id = "ou_one", .message = "one"
    }) ==
    ESP_OK);
    assert(claw_im_gateway_send_message(
    second, &(claw_im_gateway_message_t) {
        .channel = "feishu", .chat_id = "oc_two", .message = "two"
    }) ==
    ESP_OK);
    assert(claw_im_feishu_stop(one, 3000) == ESP_OK && claw_im_feishu_delete(one) == ESP_OK);
    assert(claw_im_gateway_send_message(second, &(claw_im_gateway_message_t) {
        .channel = "feishu",
        .chat_id = "oc_two",
        .message = "still two"
    }) == ESP_OK);
    assert(claw_im_feishu_stop(two, 3000) == ESP_OK && claw_im_feishu_delete(two) == ESP_OK);
    join_workers();
    assert(claw_im_gateway_stop(first, 0) == ESP_OK && claw_im_gateway_delete(first) == ESP_OK);
    assert(claw_im_gateway_stop(second, 0) == ESP_OK && claw_im_gateway_delete(second) == ESP_OK);
    assert(!atomic_load(&active_http) && !atomic_load(&active_ws));
    puts("Feishu backend tests passed");
}
