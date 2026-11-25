/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Production QQ workers/Gateway/protocol, with independent SDK threads and real base64/file checks.
#include "claw_im_qq.h"
#include "claw_paths.h"
#include "claw_task.h"
#include "claw_json.h"
#include "esp_http_client.h"
#include "esp_websocket_client.h"
#include "mbedtls/base64.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static _Thread_local int allocation_budget = -1;
static _Thread_local bool allocation_failed, measure;
static _Thread_local size_t largest;
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t s);
void *__real_realloc(void *p, size_t n);
static bool allocation(size_t n)
{
    if (measure && n > largest) {
        largest = n;
    }
    if (allocation_budget < 0) {
        return true;
    }
    if (allocation_budget--) {
        return true;
    }
    allocation_failed = true;
    return false;
}

void *__wrap_malloc(size_t n)
{
    return allocation(n) ? __real_malloc(n) : NULL;
}

void *__wrap_calloc(size_t n, size_t s)
{
    return allocation(n * s) ? __real_calloc(n, s) : NULL;
}

void *__wrap_realloc(void *p, size_t n)
{
    return allocation(n) ? __real_realloc(p, n) : NULL;
}

static const char *data_root;
const char *claw_paths_get(claw_path_root_t root)
{
    return root == CLAW_PATH_DATA ? data_root : NULL;
}

const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "host-error";
}

int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

uint32_t esp_random(void)
{
    static atomic_uint n = 1;
    return atomic_fetch_add(&n, 1);
}

static pthread_t workers[128];
static unsigned worker_count;
static atomic_int create_count, fail_create;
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
    for (unsigned i = 0; i < worker_count; ++i) {
        assert(!pthread_join(workers[i], NULL));
    }
    worker_count = 0;
}

enum { GOOD, BAD_OK, BAD_ID, BAD_STATUS, INVALID_TOKEN, OVER_BODY, CANCEL_BODY, BLOCK_BODY, SPLIT_FAIL };
static atomic_int mode, active_http, sends, tokens, uploads, close_count, active_ws, ws_created, ws_destroyed,
       identified, heartbeats;
static atomic_int feed, text_events, media_events, sent_bytes;
static atomic_bool cancelled, send_entered, release_send, block_destroy, destroy_entered, fail_ws_start;
static atomic_bool block_token, token_entered;
static claw_im_qq_handle_t current;
static char paths[2][256];
static size_t upload_size = 200003;
static bool cancel(void *ctx)
{
    (void)ctx;
    return atomic_load(&cancelled);
}

static char long_id[118], last_id[CLAW_IM_CHAT_BYTES];
static atomic_bool online;
static bool network_online(void *ctx)
{
    (void)ctx;
    return atomic_load(&online);
}

static void wait_count(atomic_int *n, int value)
{
    for (int i = 0; i < 6000 && atomic_load(n) < value; ++i) {
        usleep(1000);
    }
    assert(atomic_load(n) >= value);
}

static void wait_flag(atomic_bool *flag)
{
    for (int i = 0; i < 6000 && !atomic_load(flag); ++i) {
        usleep(1000);
    }
    assert(atomic_load(flag));
}

static void reset(int value)
{
    atomic_store(&mode, value);
    atomic_store(&sends, 0);
    atomic_store(&sent_bytes, 0);
    atomic_store(&cancelled, false);
}

struct host_http_t {
    esp_http_client_config_t config;
    const char *post;
    char auth[64];
    bool complete, closed, stream;
    int mode, declared, written;
    char *bytes;
    const char *answer;
    size_t offset;
};
static bool token_url(esp_http_client_handle_t c)
{
    return strstr(c->config.url, "getAppAccessToken") != NULL;
}

static bool gateway_url(esp_http_client_handle_t c)
{
    return strstr(c->config.url, "/gateway") != NULL;
}

static bool cdn_url(esp_http_client_handle_t c)
{
    return strstr(c->config.url, "https://cdn/") != NULL;
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(config->disable_auto_redirect && config->crt_bundle_attach && config->timeout_ms > 0 &&
           config->timeout_ms <= 2000);
    esp_http_client_handle_t c = __real_calloc(1, sizeof(*c));
    assert(c);
    c->config = *config;
    c->mode = token_url(c) || gateway_url(c) || cdn_url(c) ? GOOD : atomic_load(&mode);
    atomic_fetch_add(&active_http, 1);
    return c;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    free(c->bytes);
    free(c);
    atomic_fetch_sub(&active_http, 1);
    return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    if (!c->closed) {
        esp_http_client_event_t e = {
            .client = c, .user_data = c->config.user_data, .event_id = HTTP_EVENT_DISCONNECTED
        };
        assert(c->config.event_handler(&e) == ESP_OK);
        c->closed = true;
        atomic_fetch_add(&close_count, 1);
    }
    return ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    if (!strcmp(key, "Authorization")) {
        assert(strlen(value) < sizeof(c->auth));
        strcpy(c->auth, value);
    } else {
        assert(!strcmp(key, "Content-Type"));
    }
    return ESP_OK;
}

esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *body, int size)
{
    assert((size_t)size == strlen(body));
    c->post = body;
    return ESP_OK;
}

static void emit(esp_http_client_handle_t c, const char *body, size_t size)
{
    esp_http_client_event_t e = {.client = c,
                                 .user_data = c->config.user_data,
                                 .event_id = HTTP_EVENT_ON_DATA,
                                 .data = (void *)body,
                                 .data_len = (int)size
                                };
    (void)c->config.event_handler(&e);
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t c)
{
    int budget = allocation_budget;
    bool measured = measure;
    allocation_budget = -1;
    measure = false;
    const char *body;
    cJSON *json = c->post ? cJSON_Parse(c->post) : NULL;
    if (token_url(c)) {
        assert(json);
        atomic_fetch_add(&tokens, 1);
        atomic_store(&token_entered, true);
        while (atomic_load(&block_token)) {
            usleep(1000);
        }
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(json, "appId"));
        assert(id);
        body = !strcmp(id, "one") ? "{\"access_token\":\"token-one\",\"expires_in\":\"7200\"}"
               : "{\"access_token\":\"token-two\",\"expires_in\":7200}";
    } else if (gateway_url(c)) {
        assert(!c->post && c->auth[0]);
        body =
            !strcmp(c->auth, "QQBot token-one") ? "{\"url\":\"wss://qq.test/one\"}" : "{\"url\":\"wss://qq.test/two\"}";
    } else if (cdn_url(c)) {
        body = strstr(c->config.url, "first") ? "first-file" : "second-file";
    } else {
        assert(json && c->auth[0]);
        int count = atomic_fetch_add(&sends, 1) + 1;
        cJSON *type = cJSON_GetObjectItem(json, "msg_type");
        assert(cJSON_IsNumber(type));
        if (type->valueint == 7) {
            assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(json, "media"), "file_info")),
                           "file-token"));
        } else {
            cJSON *target = type->valueint == 2 ? cJSON_GetObjectItem(json, "markdown") : json;
            const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(target, "content"));
            assert(text && strlen(text) <= 1500);
            atomic_fetch_add(&sent_bytes, strlen(text));
        }
        if (c->mode == BLOCK_BODY) {
            atomic_store(&send_entered, true);
            while (!atomic_load(&release_send)) {
                usleep(1000);
            }
        }
        body = (c->mode == BAD_OK || (c->mode == SPLIT_FAIL && count == 2)) ? "{\"code\":9000}"
               : c->mode == BAD_ID                                          ? "{\"id\":null}"
               : c->mode == INVALID_TOKEN                                   ? "{\"code\":11244}"
               : "{\"id\":\"sent-id\"}";
    }
    cJSON_Delete(json);
    allocation_budget = budget;
    measure = measured;
    if (c->mode == OVER_BODY) {
        char *part = __real_malloc(4096);
        assert(part);
        memset(part, 'x', 4096);
        for (int i = 0; i < 40 && !c->closed; ++i) {
            emit(c, part, 4096);
        }
        free(part);
        assert(c->closed);
        return ESP_OK;
    }
    if (c->mode == CANCEL_BODY) {
        emit(c, body, 1);
        atomic_store(&cancelled, true);
        emit(c, body + 1, strlen(body) - 1);
        assert(c->closed);
    } else {
        emit(c, body, strlen(body));
    }
    c->complete = true;
    return ESP_OK;
}

int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    return c->mode == INVALID_TOKEN ? 400 : c->mode == BAD_STATUS ? 500 : 200;
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    return c->complete;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t c, int size)
{
    assert(c->auth[0] && strstr(c->config.url, "/files"));
    c->stream = true;
    c->declared = size;
    c->bytes = __real_calloc(1, size + 1);
    assert(c->bytes);
    atomic_fetch_add(&uploads, 1);
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t c, const char *bytes, int size)
{
    int n = size > 137 ? 137 : size;
    assert(c->stream && c->written + n <= c->declared);
    memcpy(c->bytes + c->written, bytes, n);
    c->written += n;
    if (c->mode == CANCEL_BODY) {
        atomic_store(&cancelled, true);
    }
    return n;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    assert(c->written == c->declared);
    int budget = allocation_budget;
    bool measured = measure;
    allocation_budget = -1;
    measure = false;
    cJSON *json = cJSON_Parse(c->bytes);
    assert(json);
    const char *encoded = cJSON_GetStringValue(cJSON_GetObjectItem(json, "file_data"));
    assert(encoded);
    unsigned char *raw = malloc(upload_size);
    assert(raw);
    size_t decoded;
    assert(!mbedtls_base64_decode(raw, upload_size, &decoded, (const unsigned char *)encoded, strlen(encoded)) &&
           decoded == upload_size);
    for (size_t i = 0; i < decoded; ++i) {
        assert(raw[i] == (unsigned char)(i % 251));
    }
    free(raw);
    cJSON_Delete(json);
    allocation_budget = budget;
    measure = measured;
    c->answer = c->mode == BAD_OK ? "{\"code\":9000}" : "{\"file_info\":\"file-token\"}";
    emit(c, c->answer, 4);
    c->offset = 4;
    return strlen(c->answer);
}

int esp_http_client_read(esp_http_client_handle_t c, char *out, int size)
{
    int n = strlen(c->answer) - c->offset;
    if (n > size) {
        n = size;
    }
    memcpy(out, c->answer + c->offset, n);
    emit(c, out, n);
    c->offset += n;
    c->complete = c->offset == strlen(c->answer);
    return n;
}

struct host_ws_t {
    esp_websocket_client_config_t config;
    pthread_t owner, task;
    void (*callback)(void *, esp_event_base_t, int32_t, void *);
    void *ctx;
    atomic_bool stop, ack;
    bool running;
};
static void event(esp_websocket_client_handle_t c, int id, void *data)
{
    c->callback(c->ctx, "ws", id, data);
}

static void ws_chunk(esp_websocket_client_handle_t c, const char *bytes, int size, int total, int offset, int opcode,
                     bool fin)
{
    esp_websocket_event_data_t e = {.client = c,
                                    .user_context = c->config.user_context,
                                    .data_ptr = bytes,
                                    .data_len = size,
                                    .payload_len = total,
                                    .payload_offset = offset,
                                    .op_code = opcode,
                                    .fin = fin
                                   };
    event(c, WEBSOCKET_EVENT_DATA, &e);
}

static void ws_json(esp_websocket_client_handle_t c, const char *json, bool fragmented)
{
    int n = strlen(json), first = 7;
    if (fragmented) {
        ws_chunk(c, json, first, first, 0, 1, false);
        ws_chunk(c, json + first, 3, n - first, 0, 0, true);
        ws_chunk(c, json + first + 3, n - first - 3, n - first, 3, 0, true);
    } else {
        ws_chunk(c, json, first, n, 0, 1, true);
        ws_chunk(c, json + first, n - first, n, first, 1, true);
    }
}

static void *ws_worker(void *ptr)
{
    esp_websocket_client_handle_t c = ptr;
    event(c, WEBSOCKET_EVENT_CONNECTED, NULL);
    ws_json(c, "{\"op\":10,\"d\":{\"heartbeat_interval\":1000}}", true);
    while (!atomic_load(&c->stop)) {
        if (atomic_exchange(&c->ack, false)) {
            ws_json(c, "{\"op\":11,\"d\":null}", false);
        }
        int next = atomic_exchange(&feed, 0);
        if (next == 1 || next == 2) {
            const char *text =
                next == 1
                ? "{\"op\":0,\"s\":1,\"t\":\"C2C_MESSAGE_CREATE\",\"d\":{\"id\":\"first\",\"author\":{\"user_"
                "openid\":\"user\"},\"content\":\"hello\"}}"
                : "{\"op\":0,\"s\":2,\"t\":\"GROUP_AT_MESSAGE_CREATE\",\"d\":{\"id\":\"second\",\"group_openid\":"
                "\"group-id\",\"author\":{\"member_openid\":\"member\"},\"content\":\"files\",\"attachments\":[{"
                "\"url\":\"https://cdn/first.txt\",\"filename\":\"first.txt\"},{\"url\":\"https://cdn/"
                "second.txt\",\"filename\":\"second.txt\"}]}}";
            ws_json(c, text, true);
        } else if (next == 3) {
            ws_chunk(c, "x", 1, 65537, 0, 1, true);
        } else if (next == 4) {
            ws_chunk(c, "{", 1, 20, 0, 1, true);
            ws_chunk(c, "}", 1, 20, 5, 1, true);
        } else if (next == 5) {
            char frame[512];
            snprintf(frame, sizeof(frame),
                     "{\"op\":0,\"s\":3,\"t\":\"C2C_MESSAGE_CREATE\",\"d\":{\"id\":\"%s\",\"author\":{\"user_openid\":"
                     "\"user\"},\"content\":\"long\"}}",
                     long_id);
            ws_json(c, frame, true);
        }
        usleep(1000);
    }
    event(c, WEBSOCKET_EVENT_DISCONNECTED, NULL);
    return NULL;
}

esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t *config)
{
    assert(config->network_timeout_ms == 2000 && config->crt_bundle_attach && config->disable_auto_reconnect);
    esp_websocket_client_handle_t c = calloc(1, sizeof(*c));
    assert(c);
    c->config = *config;
    c->owner = pthread_self();
    atomic_init(&c->stop, false);
    atomic_init(&c->ack, false);
    atomic_fetch_add(&active_ws, 1);
    atomic_fetch_add(&ws_created, 1);
    return c;
}

esp_err_t esp_websocket_register_events(esp_websocket_client_handle_t c, int id,
                                        void (*cb)(void *, esp_event_base_t, int32_t, void *), void *ctx)
{
    assert(pthread_equal(c->owner, pthread_self()) && id == WEBSOCKET_EVENT_ANY);
    c->callback = cb;
    c->ctx = ctx;
    return ESP_OK;
}

esp_err_t esp_websocket_client_start(esp_websocket_client_handle_t c)
{
    assert(pthread_equal(c->owner, pthread_self()));
    if (atomic_exchange(&fail_ws_start, false)) {
        return ESP_FAIL;
    }
    assert(!pthread_create(&c->task, NULL, ws_worker, c));
    c->running = true;
    return ESP_OK;
}

int esp_websocket_client_send_text(esp_websocket_client_handle_t c, const char *text, int size, TickType_t wait)
{
    assert(pthread_equal(c->owner, pthread_self()) && wait <= 1000 && size == (int)strlen(text));
    cJSON *root = cJSON_Parse(text);
    assert(root);
    int op = cJSON_GetObjectItem(root, "op")->valueint;
    if (op == 2) {
        const char *token = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "d"), "token"));
        assert(!strcmp(token, strstr(c->config.uri, "one") ? "QQBot token-one" : "QQBot token-two"));
        atomic_fetch_add(&identified, 1);
    } else {
        assert(op == 1);
        atomic_fetch_add(&heartbeats, 1);
        atomic_store(&c->ack, true);
    }
    cJSON_Delete(root);
    return size;
}

esp_err_t esp_websocket_client_destroy(esp_websocket_client_handle_t c)
{
    assert(pthread_equal(c->owner, pthread_self()));
    atomic_store(&destroy_entered, true);
    while (atomic_load(&block_destroy)) {
        usleep(1000);
    }
    atomic_store(&c->stop, true);
    if (c->running) {
        assert(!pthread_join(c->task, NULL));
    }
    free(c);
    atomic_fetch_sub(&active_ws, 1);
    atomic_fetch_add(&ws_destroyed, 1);
    return ESP_OK;
}

static esp_err_t ingress(const claw_im_gateway_inbound_event_t *e, void *ctx)
{
    (void)ctx;
    assert(!strcmp(e->channel, "qq"));
    assert(claw_im_qq_stop(current, 0) == ESP_ERR_INVALID_STATE);
    if (!strcmp(e->event_type, "message")) {
        bool c2c = !strcmp(e->message_id, "first") || !strncmp(e->message_id, "qq-", 3);
        assert(!strcmp(e->chat_id, c2c ? "c2c:user" : "group:group-id"));
        strcpy(last_id, e->message_id);
        atomic_fetch_add(&text_events, 1);
    } else {
        int index = atomic_load(&media_events);
        assert(index < 2);
        cJSON *root = cJSON_Parse(e->payload_json);
        assert(root);
        strcpy(paths[index], cJSON_GetStringValue(cJSON_GetObjectItem(root, "saved_path")));
        cJSON_Delete(root);
        FILE *f = fopen(paths[index], "rb");
        assert(f);
        char content[20];
        size_t size = fread(content, 1, sizeof(content), f);
        fclose(f);
        assert(size == (index ? 11 : 10) && !memcmp(content, index ? "second-file" : "first-file", size));
        atomic_fetch_add(&media_events, 1);
    }
    return ESP_OK;
}

static void *send_blocked(void *ptr)
{
    assert(claw_im_gateway_send_message(
    ptr, &(claw_im_gateway_message_t) {
        .channel = "qq", .chat_id = "c2c:user", .message = "hold"
    }) ==
    CLAW_IM_ERR_CANCELLED);
    return NULL;
}

static void *send_during_token_refresh(void *ptr)
{
    assert(claw_im_gateway_send_message(
    ptr, &(claw_im_gateway_message_t) {
        .channel = "qq", .chat_id = "c2c:user", .message = "concurrent"
    }) ==
    ESP_OK);
    return NULL;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    data_root = argv[1];
    claw_im_gateway_handle_t g;
    claw_im_gateway_config_t gateway_config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    gateway_config.inbound_handler = ingress;
    assert(claw_im_gateway_create(&gateway_config, &g) == ESP_OK);
    claw_im_qq_config_t config = {.gateway = g,
                                  .app_id = "one",
                                  .app_secret = "secret",
                                  .storage_root_dir = data_root,
                                  .enable_inbound_attachments = true,
                                  .max_inbound_file_bytes = 2 * 1024 * 1024
                                 };
    claw_im_qq_handle_t h, other = NULL;
    assert(claw_im_qq_create(&config, &h) == ESP_OK);
    current = h;
    assert(claw_im_qq_create(&config, &other) == ESP_ERR_INVALID_STATE && !other);
    atomic_store(&fail_create, 2);
    assert(claw_im_qq_start(h) == ESP_ERR_NO_MEM && claw_im_qq_delete(h) == ESP_ERR_INVALID_STATE);
    assert(claw_im_qq_stop(h, 1000) == ESP_OK);
    join_workers();
    atomic_store(&fail_create, 0);
    atomic_store(&block_token, true);
    assert(claw_im_qq_start(h) == ESP_OK);
    wait_flag(&token_entered);
    pthread_t concurrent;
    assert(!pthread_create(&concurrent, NULL, send_during_token_refresh, g));
    usleep(20000);
    assert(atomic_load(&tokens) == 1);
    atomic_store(&block_token, false);
    assert(!pthread_join(concurrent, NULL));
    wait_count(&identified, 1);
    assert(atomic_load(&tokens) == 1);
    assert(claw_im_qq_set_credentials(h, "two", "new", 0) == ESP_ERR_INVALID_STATE);
    const claw_im_gateway_control_t control = {.stop_requested = cancel};
    claw_im_gateway_message_t message = {
        .channel = "qq", .chat_id = "c2c:user", .message = "hello", .control = &control
    };
    reset(INVALID_TOKEN);
    assert(claw_im_gateway_send_message(g, &message) == ESP_ERR_INVALID_RESPONSE && atomic_load(&sends) == 1);
    reset(GOOD);
    assert(claw_im_gateway_send_message(g, &message) == ESP_OK && atomic_load(&tokens) == 2);
    int failures[] = {BAD_OK, BAD_ID, BAD_STATUS, OVER_BODY};
    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        reset(failures[i]);
        assert(claw_im_gateway_send_message(g, &message) != ESP_OK);
    }
    reset(CANCEL_BODY);
    assert(claw_im_gateway_send_message(g, &message) == CLAW_IM_ERR_CANCELLED);
    char *text = malloc(40001);
    assert(text);
    memset(text, 'x', 40000);
    text[40000] = 0;
    message.message = text;
    reset(SPLIT_FAIL);
    assert(claw_im_gateway_send_message(g, &message) != ESP_OK && atomic_load(&sends) == 2);
    reset(GOOD);
    assert(claw_im_gateway_send_message(g, &message) == ESP_OK && atomic_load(&sent_bytes) == 40000);
    free(text);
    message.message = "hello";
    bool allocations_complete = false;
    for (int i = 0; i < 200; ++i) {
        reset(GOOD);
        allocation_budget = i;
        allocation_failed = false;
        esp_err_t err = claw_im_gateway_send_message(g, &message);
        allocation_budget = -1;
        assert(allocation_failed ? err != ESP_OK : err == ESP_OK);
        if (!allocation_failed) {
            allocations_complete = true;
            break;
        }
    }
    assert(allocations_complete);
    char path[256];
    snprintf(path, sizeof(path), "%s/upload.bin", data_root);
    FILE *f = fopen(path, "wb");
    assert(f);
    for (size_t i = 0; i < upload_size; ++i) {
        fputc(i % 251, f);
    }
    fclose(f);
    const claw_im_gateway_media_t media = {
        .channel = "qq", .chat_id = "group:g", .path = path, .caption = "caption", .control = &control
    };
    reset(GOOD);
    measure = true;
    largest = 0;
    assert(claw_im_gateway_send_file(g, &media) == ESP_OK);
    measure = false;
    assert(largest < 65536);
    reset(BAD_OK);
    assert(claw_im_gateway_send_image(g, &media) == ESP_ERR_INVALID_RESPONSE && !atomic_load(&sends));
    reset(CANCEL_BODY);
    assert(claw_im_gateway_send_file(g, &media) == CLAW_IM_ERR_CANCELLED);
    reset(GOOD);
    atomic_store(&feed, 1);
    wait_count(&text_events, 1);
    atomic_store(&feed, 1);
    usleep(30000);
    assert(atomic_load(&text_events) == 1);
    memcpy(long_id, "ROBOT1.0_", 9);
    for (size_t i = 9; i < sizeof(long_id) - 1; ++i) {
        long_id[i] = (char)('A' + i % 26);
    }
    atomic_store(&feed, 5);
    wait_count(&text_events, 2);
    assert(strlen(last_id) == 19 && !strncmp(last_id, "qq-", 3));
    atomic_store(&feed, 5);
    usleep(30000);
    assert(atomic_load(&text_events) == 2);
    atomic_store(&feed, 2);
    wait_count(&media_events, 2);
    assert(strcmp(paths[0], paths[1]));
    wait_count(&heartbeats, 1);
    reset(BLOCK_BODY);
    pthread_t sender;
    assert(!pthread_create(&sender, NULL, send_blocked, g));
    wait_flag(&send_entered);
    assert(claw_im_qq_stop(h, 0) == ESP_ERR_TIMEOUT && claw_im_qq_delete(h) == ESP_ERR_INVALID_STATE);
    atomic_store(&release_send, true);
    assert(!pthread_join(sender, NULL));
    assert(claw_im_qq_stop(h, 1000) == ESP_OK);
    join_workers();
    reset(GOOD);
    atomic_store(&block_destroy, true);
    atomic_store(&destroy_entered, false);
    int before = atomic_load(&identified);
    assert(claw_im_qq_start(h) == ESP_OK);
    wait_count(&identified, before + 1);
    assert(claw_im_qq_stop(h, 1) == ESP_ERR_TIMEOUT);
    wait_flag(&destroy_entered);
    assert(claw_im_qq_delete(h) == ESP_ERR_INVALID_STATE);
    atomic_store(&block_destroy, false);
    assert(claw_im_qq_stop(h, 1000) == ESP_OK);
    join_workers();
    for (int bad = 3; bad <= 4; ++bad) {
        before = atomic_load(&identified);
        assert(claw_im_qq_start(h) == ESP_OK);
        wait_count(&identified, before + 1);
        int destroyed = atomic_load(&ws_destroyed);
        atomic_store(&feed, bad);
        wait_count(&ws_destroyed, destroyed + 1);
        assert(claw_im_qq_stop(h, 1000) == ESP_OK);
        join_workers();
    }
    atomic_store(&fail_ws_start, true);
    before = atomic_load(&ws_destroyed);
    assert(claw_im_qq_start(h) == ESP_OK);
    wait_count(&ws_destroyed, before + 1);
    assert(claw_im_qq_stop(h, 1000) == ESP_OK);
    join_workers();
    assert(claw_im_qq_set_credentials(h, "two", "new", 2) == ESP_OK);
    before = atomic_load(&identified);
    assert(claw_im_qq_start(h) == ESP_OK);
    wait_count(&identified, before + 1);
    assert(claw_im_gateway_send_message(g, &message) == ESP_OK);
    assert(claw_im_qq_stop(h, 1000) == ESP_OK);
    join_workers();
    assert(claw_im_qq_delete(h) == ESP_OK);
    assert(claw_im_gateway_stop(g, 0) == ESP_OK && claw_im_gateway_delete(g) == ESP_OK);
    claw_im_gateway_handle_t second;
    assert(claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &g) == ESP_OK);
    assert(claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &second) == ESP_OK);
    config.gateway = g;
    config.app_id = "one";
    config.enable_inbound_attachments = false;
    assert(claw_im_qq_create(&config, &h) == ESP_OK);
    config.gateway = second;
    config.app_id = "two";
    assert(claw_im_qq_create(&config, &other) == ESP_OK);
    before = atomic_load(&identified);
    assert(claw_im_qq_start(h) == ESP_OK && claw_im_qq_start(other) == ESP_OK);
    wait_count(&identified, before + 2);
    assert(claw_im_qq_stop(h, 1000) == ESP_OK);
    assert(!claw_im_gateway_channel_is_available(g, "qq") && claw_im_gateway_channel_is_available(second, "qq"));
    assert(claw_im_gateway_send_message(second, &message) == ESP_OK);
    assert(claw_im_qq_stop(other, 1000) == ESP_OK);
    join_workers();
    assert(claw_im_qq_delete(h) == ESP_OK && claw_im_qq_delete(other) == ESP_OK);
    assert(claw_im_gateway_stop(g, 0) == ESP_OK && claw_im_gateway_delete(g) == ESP_OK);
    assert(claw_im_gateway_stop(second, 0) == ESP_OK && claw_im_gateway_delete(second) == ESP_OK);
    gateway_config = (claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    gateway_config.network_ready = network_online;
    assert(claw_im_gateway_create(&gateway_config, &g) == ESP_OK);
    config.gateway = g;
    assert(claw_im_qq_create(&config, &h) == ESP_OK);
    int token_count = atomic_load(&tokens), ws_count = atomic_load(&ws_created);
    assert(claw_im_qq_start(h) == ESP_OK);
    usleep(300000);
    assert(atomic_load(&tokens) == token_count && atomic_load(&ws_created) == ws_count);
    assert(claw_im_qq_stop(h, 1000) == ESP_OK);
    join_workers();
    before = atomic_load(&identified);
    assert(claw_im_qq_start(h) == ESP_OK);
    atomic_store(&online, true);
    wait_count(&identified, before + 1);
    assert(claw_im_qq_stop(h, 1000) == ESP_OK);
    join_workers();
    assert(claw_im_qq_delete(h) == ESP_OK);
    assert(claw_im_gateway_stop(g, 0) == ESP_OK && claw_im_gateway_delete(g) == ESP_OK);
    assert(!atomic_load(&active_http) && !atomic_load(&active_ws) &&
           atomic_load(&ws_created) == atomic_load(&ws_destroyed));
    puts("PASS: QQ token synchronization, SDK connection ownership, fragmentation, streaming upload, limits, "
         "cancellation, network gating and cleanup");
}
