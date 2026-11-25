/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_internal.h"
#include "wechat_download.h"
#include "claw_task.h"
#include "claw_paths.h"
#include "claw_json.h"
#include "esp_http_client.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client)
{
    (void)client;
    abort();
}

static _Thread_local int budget = -1;
static _Thread_local bool allocation_failed;
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t s);
void *__real_realloc(void *p, size_t n);
static bool allocation(void)
{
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
    return allocation() ? __real_malloc(n) : NULL;
}

void *__wrap_calloc(size_t n, size_t s)
{
    return allocation() ? __real_calloc(n, s) : NULL;
}

void *__wrap_realloc(void *p, size_t n)
{
    return allocation() ? __real_realloc(p, n) : NULL;
}

static const char *data_root;
const char *claw_paths_get(claw_path_root_t root)
{
    return root == CLAW_PATH_DATA ? data_root : NULL;
}

const char *esp_err_to_name(esp_err_t e)
{
    (void)e;
    return "host-error";
}

uint32_t esp_random(void)
{
    static atomic_uint n = 1;
    return atomic_fetch_add(&n, 1);
}

void esp_fill_random(void *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        ((unsigned char *)p)[i] = i + 1;
    }
}

int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static pthread_t workers[128];
static unsigned thread_count;
static atomic_int task_count, fail_task, polls[2], sends[2], events[2], media[2], mode;
static atomic_bool block_poll, poll_entered, block_event, event_entered, block_send, send_entered, block_download,
       download_entered;
static atomic_bool saw_cursor, self_stop, correct_snapshot;
static claw_im_wechat_handle_t owner;
static char media_paths[2][CLAW_IM_PATH_BYTES];
static const char *reply[2];
static const char *expected_context;
typedef struct {
    TaskFunction_t fn;
    void *ctx;
} task_t;
static void *task(void *arg)
{
    task_t t = *(task_t *)arg;
    free(arg);
    t.fn(t.ctx);
    return NULL;
}

BaseType_t claw_task_create(const claw_task_config_t *c, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    assert(!out && c->stack_size >= 6144);
    if (atomic_fetch_add(&task_count, 1) + 1 == atomic_load(&fail_task)) {
        return 0;
    }
    task_t *t = __real_malloc(sizeof(*t));
    assert(t);
    *t = (task_t) {
        fn, arg
    };
    assert(thread_count < 128 && !pthread_create(&workers[thread_count++], NULL, task, t));
    return pdPASS;
}

void claw_task_delete(TaskHandle_t t)
{
    assert(!t);
    pthread_exit(NULL);
}

static void join_workers(void)
{
    for (unsigned i = 0; i < thread_count; i++) {
        assert(!pthread_join(workers[i], NULL));
    }
    thread_count = 0;
}

static void wait_flag(atomic_bool *v)
{
    for (int i = 0; i < 8000 && !atomic_load(v); i++) {
        usleep(1000);
    }
    assert(atomic_load(v));
}

static void wait_count(atomic_int *v, int n)
{
    for (int i = 0; i < 10000 && atomic_load(v) < n; i++) {
        usleep(1000);
    }
    assert(atomic_load(v) >= n);
}

enum { GOOD, QUEUE, MEDIA, MALFORMED };
esp_err_t __wrap_claw_im_wechat_api_poll(claw_im_wechat_api_handle_t api, const char *cursor, uint32_t ms,
                                         const claw_im_gateway_control_t *control, cJSON **out)
{
    (void)control;
    assert(ms > 0 && ms <= 55000);
    int index = !strcmp(api->token, "two");
    atomic_fetch_add(&polls[index], 1);
    atomic_store(&poll_entered, true);
    while (atomic_load(&block_poll)) {
        usleep(1000);
    }
    if (api->stop_requested(api->stop_ctx)) {
        *out = NULL;
        return CLAW_IM_ERR_CANCELLED;
    }
    if (cursor && *cursor) {
        atomic_store(&saw_cursor, true);
    }
    const char *body = (!cursor || !*cursor) && reply[index]
                       ? reply[index]
                       : "{\"get_updates_buf\":\"next\",\"msgs\":[],\"longpolling_timeout_ms\":35000}";
    return wechat_api_parse_json(body, strlen(body), out);
}

esp_err_t __wrap_claw_im_wechat_api_send_text(claw_im_wechat_api_handle_t api, const claw_im_gateway_message_t *m,
                                              const char *context)
{
    assert(m->message && m->chat_id);
    atomic_fetch_add(&sends[!strcmp(api->token, "two")], 1);
    atomic_store(&send_entered, true);
    while (atomic_load(&block_send)) {
        usleep(1000);
    }
    if (expected_context) {
        assert(context && !strcmp(context, expected_context));
        atomic_store(&correct_snapshot, true);
    }
    return ESP_OK;
}

esp_err_t __wrap_claw_im_wechat_api_send_image(claw_im_wechat_api_handle_t api, const claw_im_gateway_media_t *m,
                                               const char *context)
{
    (void)api;
    (void)m;
    (void)context;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_wechat_download_file(const claw_im_wechat_download_config_t *c, size_t *bytes)
{
    assert(!strcmp(c->url, "https://cdn.test/image") && c->max_plaintext_bytes == 2 * 1024 * 1024);
    atomic_store(&download_entered, true);
    while (atomic_load(&block_download)) {
        usleep(1000);
    }
    const unsigned char data[] = {0, 1, 2, 3, 4, 255};
    esp_err_t err = claw_im_attachment_save_buffer_to_file(c->path, data, sizeof(data), c->control);
    *bytes = err == ESP_OK ? sizeof(data) : 0;
    return err;
}

static esp_err_t inbound(const claw_im_gateway_inbound_event_t *e, void *ctx)
{
    int index = (int)(intptr_t)ctx;
    assert(!strcmp(e->channel, "wechat") && e->timestamp_ms > 1000000000000LL);
    if (atomic_load(&self_stop)) {
        assert(claw_im_wechat_stop(owner, 10) == ESP_ERR_INVALID_STATE);
    }
    if (e->payload_json) {
        assert(atomic_load(&events[index]) > 0); // Text always precedes media.
        cJSON *p = cJSON_Parse(e->payload_json);
        assert(p);
        const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(p, "path"));
        if (!path) {
            path = cJSON_GetStringValue(cJSON_GetObjectItem(p, "saved_path"));
        }
        assert(path && strlen(path) < sizeof(media_paths[0]));
        int n = atomic_load(&media[index]);
        assert(n < 2);
        strcpy(media_paths[n], path);
        cJSON_Delete(p);
        atomic_fetch_add(&media[index], 1);
    } else {
        assert(e->text && *e->text);
        atomic_fetch_add(&events[index], 1);
        atomic_store(&event_entered, true);
        while (atomic_load(&block_event)) {
            usleep(1000);
        }
    }
    return ESP_OK;
}

static claw_im_gateway_handle_t gateway(int index)
{
    claw_im_gateway_handle_t g = NULL;
    claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    config.inbound_handler = inbound;
    config.inbound_user_ctx = (void *)(intptr_t)index;
    assert(claw_im_gateway_create(&config, &g) == ESP_OK);
    return g;
}

static claw_im_wechat_handle_t create(claw_im_gateway_handle_t g, const char *token)
{
    claw_im_wechat_handle_t h = NULL;
    assert(claw_im_wechat_create(&(claw_im_wechat_config_t) {
        .gateway = g,
        .client = &(claw_im_wechat_client_config_t) {.token = token},
        .storage_root_dir = data_root,
        .enable_inbound_attachments = true,
        .max_inbound_file_bytes = 2 * 1024 * 1024
    },
    &h) == ESP_OK);
    return h;
}

static void reset(void)
{
    task_count = fail_task = 0;
    mode = GOOD;
    for (int i = 0; i < 2; i++) {
        polls[i] = sends[i] = events[i] = media[i] = 0;
        reply[i] = NULL;
    }
    block_poll = poll_entered = block_event = event_entered = block_send = send_entered = false;
    block_download = download_entered = saw_cursor = self_stop = correct_snapshot = false;
    expected_context = NULL;
}

static void dispose(claw_im_wechat_handle_t h, claw_im_gateway_handle_t g)
{
    assert(claw_im_wechat_stop(h, 1000) == ESP_OK);
    assert(claw_im_wechat_delete(h) == ESP_OK);
    assert(claw_im_gateway_stop(g, 1000) == ESP_OK);
    assert(claw_im_gateway_delete(g) == ESP_OK);
}

static esp_err_t send(claw_im_gateway_handle_t g, const char *event)
{
    return claw_im_gateway_send_message(
               g,
    &(claw_im_gateway_message_t) {
        .channel = "wechat", .chat_id = "chat", .message = "reply", .event_type = event
    });
}

static void *sender(void *ctx)
{
    assert(send(ctx, NULL) == ESP_OK);
    return NULL;
}

static void parse_tests(void)
{
    const char *valid = "{\"message_id\":\"9007199254740993\",\"from_user_id\":\"chat\",\"item_list\":[{\"type\":1,"
                        "\"text_item\":{\"text\":\"hello\"}}]}";
    wechat_message_t *m = NULL;
    assert(wechat_message_parse(cJSON_Parse(valid), &m, NULL) == ESP_OK);
    assert(!strcmp(m->id, "9007199254740993") && !strcmp(m->text, "hello"));
    wechat_message_delete(m);
    for (int i = 0; i < 10; i++) {
        cJSON *root = cJSON_Parse(valid);
        assert(root);
        budget = i;
        allocation_failed = false;
        esp_err_t err = wechat_message_parse(root, &m, NULL);
        budget = -1;
        if (allocation_failed) {
            assert(err != ESP_OK && !m);
        } else {
            assert(err == ESP_OK);
            wechat_message_delete(m);
        }
    }
    const char *invalid[] = {"{\"message_id\":9007199254740992,\"from_user_id\":\"chat\",\"item_list\":[]}",
                             "{\"message_id\":1.5,\"from_user_id\":\"chat\",\"item_list\":[]}",
                             "{\"message_id\":1,\"message_id\":2,\"from_user_id\":\"chat\",\"item_list\":[]}",
                             "{\"message_id\":1,\"from_user_id\":\"chat\",\"item_list\":[{\"type\":2,\"image_item\":{"
                             "\"media\":{\"full_url\":\"http://bad.test\"}}}]}",
                             "{\"message_id\":1,\"from_user_id\":\"chat\",\"item_list\":[{\"type\":2,\"image_item\":{"
                             "\"media\":{\"full_url\":\"https://cdn.test/image\",\"aes_key\":\"invalid\"}}}]}",
                             "{\"message_id\":1,\"from_user_id\":\"chat\",\"item_list\":[{\"type\":1.5}]}"
                            };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        assert(wechat_message_parse(cJSON_Parse(invalid[i]), &m, NULL) != ESP_OK && !m);
    }
    cJSON *root = cJSON_Parse(valid);
    char *long_text = malloc(CLAW_IM_TEXT_BYTES + 2);
    assert(long_text);
    memset(long_text, 'a', CLAW_IM_TEXT_BYTES);
    long_text[CLAW_IM_TEXT_BYTES] = 0;
    cJSON *part = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(root, "item_list"), 0), "text_item");
    assert(cJSON_SetValuestring(cJSON_GetObjectItem(part, "text"), long_text));
    assert(wechat_message_parse(root, &m, NULL) == ESP_OK && strlen(m->text) == CLAW_IM_TEXT_BYTES);
    wechat_message_delete(m);
    root = cJSON_Parse(valid);
    part = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(root, "item_list"), 0), "text_item");
    long_text[CLAW_IM_TEXT_BYTES] = 'a';
    long_text[CLAW_IM_TEXT_BYTES + 1] = 0;
    assert(cJSON_SetValuestring(cJSON_GetObjectItem(part, "text"), long_text));
    assert(wechat_message_parse(root, &m, NULL) != ESP_OK && !m);
    free(long_text);
}

static void wire_id_tests(void)
{
    // These are unquoted uint64 values as returned by getupdates, not doubles
    // constructed after parsing. Adjacent IDs must remain distinct for dedup.
    const char *ids[] = {"0", "9007199254740991", "9007199254740992", "9007199254740993",
                         "18446744073709551614", "18446744073709551615"
                        };
    for (unsigned i = 0; i < sizeof(ids) / sizeof(*ids); i++) {
        char wire[256];
        snprintf(wire, sizeof(wire), "{\"message_id\":%s,\"from_user_id\":\"chat\",\"group_id\":null,"
                 "\"item_list\":[{\"type\":1,\"text_item\":{\"text\":\"你好\"}}]}", ids[i]);
        cJSON *root = NULL;
        assert(wechat_api_parse_json(wire, strlen(wire), &root) == ESP_OK);
        wechat_message_t *m = NULL;
        const char *field = "unchanged";
        assert(wechat_message_parse(root, &m, &field) == ESP_OK && !field);
        assert(!strcmp(m->id, ids[i]) && !strcmp(m->text, "你好"));
        wechat_message_delete(m);
    }
    const char *invalid[] = {
        "{\"message_id\":18446744073709551616,\"from_user_id\":\"chat\",\"item_list\":[]}",
        "{\"message_id\":-1,\"from_user_id\":\"chat\",\"item_list\":[]}",
        "{\"message_id\":1.5,\"from_user_id\":\"chat\",\"item_list\":[]}",
        "{\"message_id\":9007199254740992,\"message_id\":9007199254740993,\"from_user_id\":\"chat\",\"item_list\":[]}"
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        cJSON *root = NULL;
        assert(wechat_api_parse_json(invalid[i], strlen(invalid[i]), &root) == ESP_OK);
        wechat_message_t *m = NULL;
        const char *field = NULL;
        assert(wechat_message_parse(root, &m, &field) == ESP_ERR_INVALID_RESPONSE && !m);
        assert(field && !strcmp(field, "message_id"));
    }
    // Decoded object keys locate IDs, so escaped spellings work too. Strings
    // containing JSON-looking text, and unrelated numbers, are never rewritten.
    const char *wire = " {\"msgs\":[{\"message\\u005fid\" : 18446744073709551615,\"item_list\":[],"
                       "\"text\":\"\\\"message_id\\\":9007199254740993\\\\\",\"seq\":42}],\"ret\":0} ";
    cJSON *root = NULL;
    assert(wechat_api_parse_json(wire, strlen(wire), &root) == ESP_OK);
    cJSON *item = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "msgs"), 0);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(item, "message_id")), "18446744073709551615"));
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(item, "text")), "\"message_id\":9007199254740993\\"));
    assert(cJSON_IsNumber(cJSON_GetObjectItem(item, "seq")));
    cJSON_Delete(root);
    bool complete = false;
    for (int point = 0; point < 80; point++) {
        budget = point;
        allocation_failed = false;
        esp_err_t err = wechat_api_parse_json(wire, strlen(wire), &root);
        budget = -1;
        if (allocation_failed) {
            assert(err != ESP_OK && !root);
        } else {
            assert(err == ESP_OK);
            cJSON_Delete(root);
            complete = true;
            break;
        }
    }
    assert(complete);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    data_root = argv[1];
    parse_tests();
    wire_id_tests();
    for (int i = 0; i < 14; i++) {
        claw_im_gateway_handle_t g = gateway(0);
        claw_im_wechat_handle_t h = NULL;
        budget = i;
        allocation_failed = false;
        esp_err_t err = claw_im_wechat_create(&(claw_im_wechat_config_t) {
            .gateway = g
        }, &h);
        budget = -1;
        if (allocation_failed) {
            assert(err != ESP_OK && !h);
        } else {
            assert(err == ESP_OK);
            assert(claw_im_wechat_delete(h) == ESP_OK);
        }
        assert(claw_im_gateway_stop(g, 1000) == ESP_OK);
        assert(claw_im_gateway_delete(g) == ESP_OK);
    }
    for (int i = 1; i <= 2; i++) {
        reset();
        claw_im_gateway_handle_t g = gateway(0);
        owner = create(g, "one");
        fail_task = i;
        assert(claw_im_wechat_start(owner) == ESP_ERR_NO_MEM);
        assert(claw_im_wechat_delete(owner) == ESP_ERR_INVALID_STATE);
        assert(claw_im_wechat_start(owner) == ESP_ERR_INVALID_STATE);
        dispose(owner, g);
        join_workers();
    }
    reset();
    claw_im_gateway_handle_t g = gateway(0);
    owner = create(g, "one");
    block_poll = true;
    assert(claw_im_wechat_start(owner) == ESP_OK);
    wait_flag(&poll_entered);
    assert(claw_im_wechat_set_client(owner, &(claw_im_wechat_client_config_t) {
        .token = "two"
    }) ==
    ESP_ERR_INVALID_STATE);
    assert(claw_im_wechat_stop(owner, 10) == ESP_ERR_TIMEOUT && claw_im_wechat_delete(owner) == ESP_ERR_INVALID_STATE);
    block_poll = false;
    assert(claw_im_wechat_stop(owner, 1000) == ESP_OK);
    assert(claw_im_wechat_set_client(owner, &(claw_im_wechat_client_config_t) {
        .token = "two"
    }) == ESP_OK);
    assert(claw_im_wechat_start(owner) == ESP_OK && send(g, NULL) == ESP_OK && atomic_load(&sends[1]) == 1);
    dispose(owner, g);
    join_workers();
    reset();
    g = gateway(0);
    owner = create(g, "one");
    assert(claw_im_wechat_start(owner) == ESP_OK);
    for (int i = 0; i < 8; i++) {
        assert(send(g, "agent_stage") == ESP_OK);
    }
    assert(atomic_load(&sends[0]) == 6);
    assert(send(g, NULL) == ESP_OK && send(g, "agent_stage") == ESP_OK);
    assert(atomic_load(&sends[0]) == 8);
    char token[2049];
    memset(token, 'x', sizeof(token) - 1);
    token[sizeof(token) - 1] = 0;
    for (int i = 0; i < 32; i++) {
        char chat[24];
        snprintf(chat, sizeof(chat), "chat%d", i);
        assert(wechat_remember_context(owner, chat, token) == ESP_OK);
    }
    assert(owner->context_bytes <= WECHAT_CONTEXT_TOTAL_BYTES);
    assert(wechat_remember_context(owner, "chat", "before") == ESP_OK);
    expected_context = "before";
    block_send = true;
    send_entered = false;
    pthread_t sending;
    assert(!pthread_create(&sending, NULL, sender, g));
    wait_flag(&send_entered);
    assert(wechat_remember_context(owner, "chat", "after") == ESP_OK);
    block_send = false;
    assert(!pthread_join(sending, NULL) && atomic_load(&correct_snapshot));
    expected_context = NULL;
    dispose(owner, g);
    join_workers();
    reset();
    // Slow callbacks fill the bounded queue. Retained cursor allows redelivery; dedup suppresses admitted duplicates.
    cJSON *batch = cJSON_CreateObject(), *list = cJSON_AddArrayToObject(batch, "msgs");
    assert(list);
    assert(cJSON_AddStringToObject(batch, "get_updates_buf", "next"));
    for (int i = 0; i < 12; i++) {
        cJSON *m = cJSON_CreateObject();
        assert(m && cJSON_AddItemToArray(list, m));
        assert(cJSON_AddNumberToObject(m, "message_id", i) && cJSON_AddStringToObject(m, "from_user_id", "chat"));
        cJSON *items = cJSON_AddArrayToObject(m, "item_list"), *item = cJSON_CreateObject();
        assert(items && item && cJSON_AddItemToArray(items, item) && cJSON_AddNumberToObject(item, "type", 1));
        assert(cJSON_AddStringToObject(cJSON_AddObjectToObject(item, "text_item"), "text", "hello"));
    }
    char *wire = cJSON_PrintUnformatted(batch);
    assert(wire);
    cJSON_Delete(batch);
    reply[0] = wire;
    g = gateway(0);
    owner = create(g, "one");
    block_event = true;
    self_stop = true;
    assert(claw_im_wechat_start(owner) == ESP_OK);
    wait_flag(&event_entered);
    wait_count(&polls[0], 2);
    assert(!atomic_load(&saw_cursor));
    block_event = false;
    wait_count(&events[0], 12);
    wait_flag(&saw_cursor);
    assert(atomic_load(&events[0]) == 12);
    dispose(owner, g);
    join_workers();
    free(wire);
    reset();
    // A malformed message does not prevent admission of two adjacent large IDs;
    // the repeated ID is delivered only once, with its reply context retained.
    reply[0] = "{\"get_updates_buf\":\"next\",\"msgs\":["
               "{\"message_id\":-1,\"from_user_id\":\"chat\",\"item_list\":[]},"
               "{\"message_id\":9007199254740992,\"from_user_id\":\"chat\",\"context_token\":\"wire-context\","
               "\"item_list\":[{\"type\":1,\"text_item\":{\"text\":\"你好\"}}]},"
               "{\"message_id\":9007199254740993,\"from_user_id\":\"chat\",\"context_token\":\"wire-context\","
               "\"item_list\":[{\"type\":1,\"text_item\":{\"text\":\"hello\"}}]},"
               "{\"message_id\":9007199254740993,\"from_user_id\":\"chat\",\"item_list\":[]}]}";
    g = gateway(0);
    owner = create(g, "one");
    assert(claw_im_wechat_start(owner) == ESP_OK);
    wait_count(&events[0], 2);
    wait_flag(&saw_cursor);
    assert(atomic_load(&events[0]) == 2);
    expected_context = "wire-context";
    assert(send(g, NULL) == ESP_OK && atomic_load(&correct_snapshot));
    dispose(owner, g);
    join_workers();
    reset();
    reply[0] = "{\"get_updates_buf\":\"next\",\"msgs\":[{\"message_id\":\"9007199254740993\",\"from_user_id\":\"chat\","
               "\"item_list\":[{\"type\":2,\"image_item\":{\"media\":{\"full_url\":\"https://cdn.test/"
               "image\"}}},{\"type\":1,\"text_item\":{\"text\":\"hello\"}},{\"type\":2,\"image_item\":{\"media\":{"
               "\"full_url\":\"https://cdn.test/image\"}}}]}]}";
    g = gateway(0);
    owner = create(g, "one");
    block_download = true;
    assert(claw_im_wechat_start(owner) == ESP_OK);
    wait_flag(&download_entered);
    wait_count(&polls[0], 3);
    assert(atomic_load(&events[0]) == 1 && !atomic_load(&media[0]));
    block_download = false;
    wait_count(&media[0], 2);
    assert(strcmp(media_paths[0], media_paths[1]));
    dispose(owner, g);
    join_workers();
    reset();
    g = gateway(0);
    owner = create(g, "one");
    claw_im_gateway_handle_t g2 = gateway(1);
    claw_im_wechat_handle_t two = create(g2, "two");
    assert(claw_im_wechat_start(owner) == ESP_OK && claw_im_wechat_start(two) == ESP_OK);
    assert(send(g, NULL) == ESP_OK && send(g2, NULL) == ESP_OK);
    dispose(owner, g);
    assert(send(g2, NULL) == ESP_OK && atomic_load(&sends[1]) == 2);
    dispose(two, g2);
    join_workers();
    puts("WeChat native backend tests passed");
}
