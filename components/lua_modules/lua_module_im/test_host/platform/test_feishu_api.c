/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "feishu_api.h"
#include "claw_paths.h"
#include "esp_http_client.h"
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
static atomic_int mode, active_http, tokens, sends, uploads, sent_bytes, cards;
static atomic_bool cancelled, block_token, token_entered;
static size_t upload_size = 200003;
static bool stop(void *ctx)
{
    return atomic_load((atomic_bool *)ctx);
}

struct host_http_t {
    esp_http_client_config_t config;
    const char *post, *answer;
    char auth[64];
    int mode, declared, written;
    bool closed, complete;
    char *bytes;
    size_t offset;
};
static bool token_url(esp_http_client_handle_t c)
{
    return strstr(c->config.url, "/tenant_access_token/");
}

static bool endpoint_url(esp_http_client_handle_t c)
{
    return strstr(c->config.url, "/ws/endpoint");
}

static bool resource_url(esp_http_client_handle_t c)
{
    return strstr(c->config.url, "/resources/");
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(config->disable_auto_redirect && config->crt_bundle_attach && config->timeout_ms > 0 &&
           config->timeout_ms <= 2000);
    esp_http_client_handle_t c = __real_calloc(1, sizeof(*c));
    assert(c);
    c->config = *config;
    c->mode = atomic_load(&mode);
    if (token_url(c) && c->mode != BAD_TTL) {
        c->mode = GOOD;
    }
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

static void emit(esp_http_client_handle_t c, const void *data, size_t size)
{
    esp_http_client_event_t e = {.client = c,
                                 .user_data = c->config.user_data,
                                 .event_id = HTTP_EVENT_ON_DATA,
                                 .data = (void *)data,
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
    cJSON *json = c->post ? cJSON_Parse(c->post) : NULL;
    const char *answer;
    if (token_url(c)) {
        assert(json && !c->auth[0]);
        atomic_fetch_add(&tokens, 1);
        atomic_store(&token_entered, true);
        while (atomic_load(&block_token)) {
            usleep(1000);
        }
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(json, "app_id"));
        assert(id);
        answer = c->mode == BAD_TTL   ? "{\"code\":0,\"tenant_access_token\":\"token\",\"expire\":1.5}"
                 : !strcmp(id, "one") ? "{\"code\":0,\"tenant_access_token\":\"one\",\"expire\":7200}"
                 : "{\"code\":0,\"tenant_access_token\":\"two\",\"expire\":7200}";
    } else if (endpoint_url(c)) {
        assert(json && cJSON_GetObjectItem(json, "AppID") && cJSON_GetObjectItem(json, "AppSecret") && !c->auth[0]);
        answer = "{\"code\":0,\"data\":{\"URL\":\"wss://feishu.test/?service_id=42\",\"ClientConfig\":{\"PingInterval\":1,\"ReconnectInterval\":1,\"ReconnectNonce\":0}}}";
    } else if (resource_url(c)) {
        assert(c->auth[0]);
#ifndef FEISHU_BACKEND_TEST
        assert(strstr(c->config.url, "/a%2Fb/resources/key%3Fx?type=image"));
#endif
        esp_http_client_event_t e = {.client = c,
                                     .user_data = c->config.user_data,
                                     .event_id = HTTP_EVENT_ON_HEADER,
                                     .header_key = "Content-Type",
                                     .header_value = " image/png ; charset=binary"
                                    };
        assert(c->config.event_handler(&e) == ESP_OK);
        answer = "fake png bytes";
    } else {
        assert(json && (!strcmp(c->auth, "Bearer one") || !strcmp(c->auth, "Bearer two")));
        const char *kind = cJSON_GetStringValue(cJSON_GetObjectItem(json, "msg_type"));
        assert(kind);
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(json, "content"));
        assert(text);
        cJSON *content = cJSON_Parse(text);
        assert(content);
        const char *chat = cJSON_GetStringValue(cJSON_GetObjectItem(json, "receive_id"));
        if (!strcmp(chat, "oc_two")) {
            assert(!strcmp(c->auth, "Bearer two"));
        }
        int count = atomic_fetch_add(&sends, 1) + 1;
        if (!strcmp(kind, "text")) {
            const char *part = cJSON_GetStringValue(cJSON_GetObjectItem(content, "text"));
            assert(part && strlen(part) <= 1800);
            atomic_fetch_add(&sent_bytes, strlen(part));
        } else if (!strcmp(kind, "interactive")) {
            atomic_fetch_add(&cards, 1);
        } else {
            assert(cJSON_GetObjectItem(content, !strcmp(kind, "image") ? "image_key" : "file_key"));
        }
        cJSON_Delete(content);
        answer = c->mode == BAD_CODE || (c->mode == SPLIT_FAIL && count == 2) ? "{\"code\":1}"
                 : c->mode == BAD_TOKEN                                       ? "{\"code\":99991663}"
                 : c->mode == BAD_ID ? "{\"code\":0,\"data\":{\"message_id\":null}}"
                 : "{\"code\":0,\"data\":{\"message_id\":\"sent\"}}";
    }
    cJSON_Delete(json);
    allocation_budget = budget;
    measure = measured;
    if (c->mode == OVER_BODY) {
        char *part = __real_malloc(4096);
        memset(part, 'x', 4096);
        for (int i = 0; i < 40 && !c->closed; i++) {
            emit(c, part, 4096);
        }
        free(part);
        assert(c->closed);
        return ESP_OK;
    }
    if (c->mode == CANCEL_BODY) {
        emit(c, answer, 1);
        atomic_store(&cancelled, true);
        emit(c, answer + 1, strlen(answer) - 1);
        assert(c->closed);
    } else {
        emit(c, answer, strlen(answer));
    }
    c->complete = c->mode != INCOMPLETE;
    return ESP_OK;
}

int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    return c->mode == BAD_STATUS ? 500 : c->mode == BAD_TOKEN ? 400 : 200;
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    return c->complete;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t c, int size)
{
    assert(c->auth[0] && (strstr(c->config.url, "/files") || strstr(c->config.url, "/images")));
    c->declared = size;
    c->bytes = __real_calloc(1, size + 1);
    assert(c->bytes);
    atomic_fetch_add(&uploads, 1);
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t c, const char *data, int size)
{
    int n = size > 137 ? 137 : size;
    assert(c->written + n <= c->declared);
    memcpy(c->bytes + c->written, data, n);
    c->written += n;
    if (c->mode == CANCEL_BODY) {
        atomic_store(&cancelled, true);
    }
    return n;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    assert(c->declared == c->written);
    const char *start = strstr(c->bytes, "filename=\"");
    assert(start);
    start = strstr(start, "\r\n\r\n");
    assert(start);
    start += 4;
    assert(start + upload_size < c->bytes + c->written);
    for (size_t i = 0; i < upload_size; i++) {
        assert((unsigned char)start[i] == i % 251);
    }
    assert(!strncmp(start + upload_size, "\r\n------claw-feishu-", 20));
    c->answer = c->mode == BAD_UPLOAD              ? "{\"code\":1}"
                : strstr(c->config.url, "/images") ? "{\"code\":0,\"data\":{\"image_key\":\"img-key\"}}"
                : "{\"code\":0,\"data\":{\"file_key\":\"file-key\"}}";
    return strlen(c->answer);
}

int esp_http_client_read(esp_http_client_handle_t c, char *buffer, int size)
{
    size_t n = strlen(c->answer) - c->offset;
    if (n > (size_t)size) {
        n = size;
    }
    if (n > 5) {
        n = 5;
    }
    memcpy(buffer, c->answer + c->offset, n);
    emit(c, c->answer + c->offset, n);
    c->offset += n;
    if (c->offset == strlen(c->answer)) {
        c->complete = true;
    }
    return n;
}

static void reset(int m)
{
    assert(!atomic_load(&active_http));
    atomic_store(&mode, m);
    atomic_store(&cancelled, false);
    atomic_store(&sends, 0);
    atomic_store(&sent_bytes, 0);
    atomic_store(&cards, 0);
    atomic_store(&uploads, 0);
}
#ifndef FEISHU_BACKEND_TEST
static claw_im_feishu_api_handle_t create(const char *id)
{
    claw_im_feishu_api_handle_t h = NULL;
    assert(claw_im_feishu_api_create(
    &(claw_im_feishu_api_config_t) {
        .app_id = id, .app_secret = "secret", .stop_requested = stop, .stop_ctx = &cancelled
    },
    &h) == ESP_OK);
    return h;
}

static void *concurrent(void *ctx)
{
    assert(claw_im_feishu_api_send_message(
    ctx, &(claw_im_gateway_message_t) {
        .chat_id = "ou_one", .message = "hello"
    }) == ESP_OK);
    return NULL;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    data_root = argv[1];
    claw_im_feishu_api_handle_t h = create("one");
    claw_im_gateway_message_t message = {.chat_id = "ou_one", .message = "hello"};
    atomic_store(&block_token, true);
    pthread_t workers[8];
    for (int i = 0; i < 8; i++) {
        assert(!pthread_create(&workers[i], NULL, concurrent, h));
    }
    for (int i = 0; i < 2000 && !atomic_load(&token_entered); i++) {
        usleep(1000);
    }
    assert(atomic_load(&token_entered));
    usleep(20000);
    assert(atomic_load(&tokens) == 1);
    atomic_store(&block_token, false);
    for (int i = 0; i < 8; i++) {
        assert(!pthread_join(workers[i], NULL));
    }
    assert(atomic_load(&tokens) == 1 && atomic_load(&sends) == 8);
    cJSON *endpoint = NULL;
    assert(claw_im_feishu_api_get_endpoint(h, NULL, &endpoint) == ESP_OK);
    cJSON_Delete(endpoint);
    reset(BAD_CODE);
    assert(claw_im_feishu_api_send_message(h, &message) != ESP_OK);
    assert(atomic_load(&sends) == 1 && atomic_load(&cards) == 1); // No uncertain-response fallback.
    const int errors[] = {BAD_ID, BAD_STATUS, OVER_BODY, CANCEL_BODY, INCOMPLETE};
    for (size_t i = 0; i < sizeof(errors) / sizeof(*errors); i++) {
        reset(errors[i]);
        assert(claw_im_feishu_api_send_message(h, &message) != ESP_OK);
        assert(!atomic_load(&active_http));
    }
    reset(BAD_TOKEN);
    assert(claw_im_feishu_api_send_message(h, &message) != ESP_OK);
    int count = atomic_load(&tokens);
    reset(GOOD);
    assert(claw_im_feishu_api_send_message(h, &message) == ESP_OK);
    assert(atomic_load(&tokens) == count + 1);
    char *long_text = malloc(40001);
    memset(long_text, 'a', 40000);
    long_text[40000] = 0;
    message.message = long_text;
    reset(GOOD);
    assert(claw_im_feishu_api_send_message(h, &message) == ESP_OK);
    assert(!atomic_load(&cards) && atomic_load(&sent_bytes) == 40000);
    reset(SPLIT_FAIL);
    assert(claw_im_feishu_api_send_message(h, &message) != ESP_OK && atomic_load(&sends) == 2);
    free(long_text);
    message.message = "hello";
    bool reached_success = false;
    for (int budget = 0; budget < 180; budget++) {
        reset(GOOD);
        allocation_budget = budget;
        allocation_failed = false;
        esp_err_t err = claw_im_feishu_api_send_message(h, &message);
        allocation_budget = -1;
        assert(!atomic_load(&active_http));
        if (allocation_failed) {
            assert(err != ESP_OK);
        } else {
            assert(err == ESP_OK);
            reached_success = true;
            break;
        }
    }
    assert(reached_success);
    char path[256];
    snprintf(path, sizeof(path), "%s/upload.bin", data_root);
    FILE *f = fopen(path, "wb");
    assert(f);
    for (size_t i = 0; i < upload_size; i++) {
        assert(fputc(i % 251, f) != EOF);
    }
    assert(!fclose(f));
    claw_im_gateway_media_t media = {.chat_id = "ou_one", .path = path, .caption = "caption"};
    reset(GOOD);
    measure = true;
    largest = 0;
    assert(claw_im_feishu_api_send_file(h, &media) == ESP_OK);
    measure = false;
    assert(largest < 65536 && atomic_load(&uploads) == 1 && atomic_load(&sends) == 2);
    reached_success = false;
    media.caption = NULL;
    for (int budget = 0; budget < 220; budget++) {
        reset(GOOD);
        allocation_budget = budget;
        allocation_failed = false;
        esp_err_t err = claw_im_feishu_api_send_file(h, &media);
        allocation_budget = -1;
        assert(!atomic_load(&active_http));
        if (allocation_failed) {
            assert(err != ESP_OK);
        } else {
            assert(err == ESP_OK);
            reached_success = true;
            break;
        }
    }
    assert(reached_success);
    reset(BAD_UPLOAD);
    assert(claw_im_feishu_api_send_image(h, &media) != ESP_OK);
    assert(atomic_load(&uploads) == 1 && !atomic_load(&sends));
    reset(CANCEL_BODY);
    assert(claw_im_feishu_api_send_file(h, &media) == CLAW_IM_ERR_CANCELLED && !atomic_load(&sends));
    reset(GOOD);
    char downloaded[256];
    snprintf(downloaded, sizeof(downloaded), "%s/image.bin", data_root);
    claw_im_attachment_download_result_t result;
    claw_im_feishu_resource_config_t resource = {
        .message_id = "a/b", .resource_key = "key?x", .kind = "image", .path = downloaded, .max_bytes = 1024
    };
    assert(claw_im_feishu_api_download(h, &resource, &result) == ESP_OK);
    assert(result.size_bytes == 14 && !strcmp(result.mime, "image/png"));
    f = fopen(downloaded, "rb");
    assert(f);
    char bytes[20] = {0};
    assert(fread(bytes, 1, sizeof(bytes), f) == 14);
    fclose(f);
    assert(!strcmp(bytes, "fake png bytes"));
    reset(CANCEL_BODY);
    assert(claw_im_feishu_api_download(h, &resource, &result) == CLAW_IM_ERR_CANCELLED);
    assert(!result.size_bytes && !result.mime[0]);
    f = fopen(downloaded, "rb");
    assert(f);
    memset(bytes, 0, sizeof(bytes));
    assert(fread(bytes, 1, sizeof(bytes), f) == 14);
    fclose(f);
    assert(!strcmp(bytes, "fake png bytes"));
    reset(GOOD);
    claw_im_feishu_api_handle_t second = create("two");
    assert(claw_im_feishu_api_send_message(
    second, &(claw_im_gateway_message_t) {
        .chat_id = "oc_two", .message = "hi"
    }) == ESP_OK);
    claw_im_feishu_api_delete(h);
    assert(claw_im_feishu_api_send_message(
    second, &(claw_im_gateway_message_t) {
        .chat_id = "oc_two", .message = "still works"
    }) == ESP_OK);
    claw_im_feishu_api_delete(second);
    reset(BAD_TTL);
    h = create("one");
    assert(claw_im_feishu_api_send_message(h, &message) != ESP_OK && !atomic_load(&sends));
    claw_im_feishu_api_delete(h);
    assert(!atomic_load(&active_http));
    puts("Feishu API tests passed");
}

#endif
