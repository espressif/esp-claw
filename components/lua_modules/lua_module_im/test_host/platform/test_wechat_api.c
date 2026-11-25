/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_api.h"
#include "claw_json.h"
#include "esp_http_client.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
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

static atomic_int mode, active, calls, polls, sends, uploads, negotiations, text_bytes;
static atomic_bool cancelled;
static int64_t now = 1000000, response_delay;
int64_t esp_timer_get_time(void)
{
    return now;
}

const char *esp_err_to_name(esp_err_t e)
{
    (void)e;
    return "host-error";
}

uint32_t esp_random(void)
{
    static atomic_uint value = 1;
    return atomic_fetch_add(&value, 1);
}

void esp_fill_random(void *bytes, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        ((unsigned char *)bytes)[i] = i + 1;
    }
}

static bool stop(void *ctx)
{
    (void)ctx;
    return atomic_load(&cancelled);
}

static const claw_im_gateway_control_t control = {.stop_requested = stop};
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
static pthread_mutex_t history_mutex = PTHREAD_MUTEX_INITIALIZER;
static char collected[65537], last_id[32], image_key[45];
static int history[32], history_count;
static const char *expected_context;
struct host_http_t {
    esp_http_client_config_t config;
    char *body, auth[64], uin[32];
    size_t written, size;
    bool complete, closed, cdn;
};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c)
{
    assert(c->disable_auto_redirect && c->crt_bundle_attach && c->timeout_ms > 0 && c->method == HTTP_METHOD_POST);
    bool poll = strstr(c->url, "getupdates");
    assert(c->timeout_ms <= (poll ? 60000 : 2000));
    esp_http_client_handle_t h = __real_calloc(1, sizeof(*h));
    assert(h);
    h->config = *c;
    h->cdn = strstr(c->url, "cdn.test");
    atomic_fetch_add(&active, 1);
    return h;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t h)
{
    free(h->body);
    free(h);
    atomic_fetch_sub(&active, 1);
    return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t h)
{
    h->closed = true;
    return ESP_OK;
}

esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t h, int ms)
{
    assert(ms > 0 && ms <= h->config.timeout_ms);
    return ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t h, const char *k, const char *v)
{
    assert(v && *v);
    if (!strcmp(k, "Authorization")) {
        assert(strlen(v) < sizeof(h->auth));
        strcpy(h->auth, v);
    } else if (!strcmp(k, "X-WECHAT-UIN")) {
        assert(strlen(v) < sizeof(h->uin));
        strcpy(h->uin, v);
    } else if (!strcmp(k, "iLink-App-Id")) {
        assert(!strcmp(v, "bot"));
    } else if (!strcmp(k, "iLink-App-ClientVersion")) {
        assert(!strcmp(v, "131329"));
    } else if (!strcmp(k, "AuthorizationType")) {
        assert(!strcmp(v, "ilink_bot_token"));
    } else {
        assert(!strcmp(k, "Content-Type") || !strcmp(k, "SKRouteTag"));
    }
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t h, int size)
{
    assert(size > 0);
    h->size = size;
    h->body = __real_malloc(size + 1);
    assert(h->body);
    h->body[size] = 0;
    atomic_fetch_add(&calls, 1);
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t h, const char *bytes, int n)
{
    assert(!h->closed && n > 0 && n <= 2048);
    if (n > 23) {
        n = 23;
    }
    assert((size_t)n <= h->size - h->written);
    memcpy(h->body + h->written, bytes, n);
    h->written += n;
    return n;
}

static void emit(esp_http_client_handle_t h, const char *body)
{
    size_t n = strlen(body);
    esp_http_client_event_t e = {.client = h,
                                 .user_data = h->config.user_data,
                                 .event_id = HTTP_EVENT_ON_DATA,
                                 .data = (void *)body,
                                 .data_len = (int)n
                                };
    (void)h->config.event_handler(&e);
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h)
{
    assert(h->written == h->size);
    int fault = atomic_load(&mode), saved = budget;
    budget = -1;
    const char *response = "{\"ret\":0}";
    if (h->cdn) {
        assert(!h->auth[0] && h->size == 32);
        atomic_fetch_add(&uploads, 1);
        esp_http_client_event_t e = {.client = h,
                                     .user_data = h->config.user_data,
                                     .event_id = HTTP_EVENT_ON_HEADER,
                                     .header_key = "x-encrypted-param",
                                     .header_value = "download-param"
                                    };
        budget = saved;
        (void)h->config.event_handler(&e);
        h->complete = true;
        return 0;
    }
    assert(h->uin[0] && !strcmp(h->auth, strstr(h->config.url, "/two/") ? "Bearer two" : "Bearer one"));
    cJSON *body = cJSON_Parse(h->body);
    assert(cJSON_IsObject(body));
    assert(cJSON_IsObject(cJSON_GetObjectItem(body, "base_info")));
    if (strstr(h->config.url, "getupdates")) {
        assert(cJSON_IsString(cJSON_GetObjectItem(body, "get_updates_buf")));
        atomic_fetch_add(&polls, 1);
        response = "{\"ret\":0,\"get_updates_buf\":\"next\",\"longpolling_timeout_ms\":35000,\"msgs\":[]}";
        if (fault == LARGE_ID_REPLY) {
            response = "{\"ret\":0,\"get_updates_buf\":\"next\",\"msgs\":["
                       "{\"message_id\":9007199254740992},{\"message_id\":9007199254740993},"
                       "{\"message_id\":18446744073709551615}]}";
        }
    } else if (strstr(h->config.url, "getuploadurl")) {
        atomic_fetch_add(&negotiations, 1);
        assert(cJSON_GetObjectItem(body, "rawsize")->valuedouble == 17 &&
               cJSON_GetObjectItem(body, "filesize")->valuedouble == 32);
        assert(strlen(cJSON_GetStringValue(cJSON_GetObjectItem(body, "rawfilemd5"))) == 32);
        assert(strlen(cJSON_GetStringValue(cJSON_GetObjectItem(body, "aeskey"))) == 32);
        response =
            fault == BAD_UPLOAD_URL ? "{\"ret\":0,\"upload_full_url\":false}" : "{\"ret\":0,\"upload_param\":\"p+/=\"}";
    } else {
        assert(strstr(h->config.url, "sendmessage"));
        int count = atomic_fetch_add(&sends, 1) + 1;
        const cJSON *msg = cJSON_GetObjectItem(body, "msg"), *list = cJSON_GetObjectItem(msg, "item_list"),
                     *item = cJSON_GetArrayItem(list, 0);
        assert(cJSON_IsObject(msg) && cJSON_GetArraySize(list) == 1 && cJSON_IsObject(item));
        const char *context = cJSON_GetStringValue(cJSON_GetObjectItem(msg, "context_token"));
        if (expected_context) {
            assert(context && !strcmp(context, expected_context));
        } else {
            assert(!context);
        }
        int type = cJSON_GetObjectItem(item, "type")->valueint;
        pthread_mutex_lock(&history_mutex);
        assert(history_count < 32);
        history[history_count++] = type;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(msg, "client_id"));
        assert(id && strcmp(id, last_id));
        strcpy(last_id, id);
        if (type == 1) {
            const char *text =
                cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(item, "text_item"), "text"));
            assert(text && strlen(text) <= 4000 && claw_json_utf8_valid(text, strlen(text)));
            size_t offset = atomic_fetch_add(&text_bytes, strlen(text));
            assert(offset + strlen(text) <= 65536);
            memcpy(collected + offset, text, strlen(text));
        } else {
            assert(type == 2);
            const cJSON *image = cJSON_GetObjectItem(item, "image_item"), *media = cJSON_GetObjectItem(image, "media");
            assert(cJSON_GetObjectItem(image, "mid_size")->valuedouble == 32);
            assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(media, "encrypt_query_param")), "download-param"));
            strcpy(image_key, cJSON_GetStringValue(cJSON_GetObjectItem(media, "aes_key")));
        }
        pthread_mutex_unlock(&history_mutex);
        if ((fault == SPLIT_FAIL && count == 2) || (fault == SEND_IMAGE_FAIL && type == 2)) {
            response = "{\"ret\":1}";
        }
    }
    cJSON_Delete(body);
    budget = saved;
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
        atomic_store(&cancelled, true);
    }
    if (response_delay) {
        now += response_delay;
    }
    emit(h, response);
    h->complete = true;
    return strlen(response);
}

int esp_http_client_read(esp_http_client_handle_t h, char *b, int n)
{
    (void)h;
    (void)b;
    (void)n;
    abort();
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t h)
{
    return h->complete;
}

int esp_http_client_get_status_code(esp_http_client_handle_t h)
{
    return h->cdn && atomic_load(&mode) == UPLOAD_FAIL ? 500 : 200;
}

static void reset(void)
{
    assert(!atomic_load(&active));
    atomic_store(&mode, GOOD);
    atomic_store(&cancelled, false);
    calls = polls = sends = uploads = negotiations = text_bytes = 0;
    memset(collected, 0, sizeof(collected));
    memset(last_id, 0, sizeof(last_id));
    history_count = 0;
    expected_context = NULL;
    now = 1000000; response_delay = 0;
}

static claw_im_wechat_api_handle_t create(const char *token)
{
    claw_im_wechat_api_handle_t h = NULL;
    const char *base = !strcmp(token, "two") ? "https://api.test/two/" : "https://api.test/one/";
    assert(claw_im_wechat_api_create(&(claw_im_wechat_api_config_t) {
        .token = token,
        .base_url = base,
        .cdn_base_url = "https://cdn.test/c2c",
        .stop_requested = stop
    },
    &h) == ESP_OK);
    return h;
}

static esp_err_t text_send(claw_im_wechat_api_handle_t h, const char *text)
{
    return claw_im_wechat_api_send_text(
    h, &(claw_im_gateway_message_t) {
        .chat_id = "chat", .message = text, .control = &control
    }, expected_context);
}

static void *poll_concurrently(void *ctx)
{
    for (int i = 0; i < 8; i++) {
        cJSON *result = NULL;
        assert(claw_im_wechat_api_poll(ctx, "cursor", 0, NULL, &result) == ESP_OK);
        cJSON_Delete(result);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    char token[] = "one";
    claw_im_wechat_api_handle_t h = create(token);
    token[0] = 'x';
    char *text = __real_malloc(40004);
    assert(text);
    memset(text, 'x', 40003);
    memcpy(text + 3999, "\xe4\xb8\xad", 3);
    text[40003] = 0;
    reset();
    expected_context = "context-one";
    assert(text_send(h, text) == ESP_OK && text_bytes == 40003 && !memcmp(collected, text, 40003) && sends == 11);
    reset();
    mode = SPLIT_FAIL;
    assert(text_send(h, text) != ESP_OK && sends == 2);
    for (int m = BAD_CODE; m <= BAD_JSON; m++) {
        reset();
        mode = m;
        assert(text_send(h, "hello") != ESP_OK && sends == 1);
    }
    reset();
    assert(text_send(h, "bad\xc0\x80") == ESP_ERR_INVALID_ARG && !calls);
    assert(text_send(h, "") == ESP_ERR_INVALID_ARG && !calls);
    expected_context = "bad\xff";
    assert(text_send(h, "hi") == ESP_ERR_INVALID_ARG && !calls);
    expected_context = NULL;
    reset();
    mode = CANCEL_REPLY;
    assert(text_send(h, "hi") == CLAW_IM_ERR_CANCELLED && sends == 1);
    reset();
    char *long_text = __real_malloc(65001); assert(long_text); memset(long_text, 'z', 65000); long_text[65000] = 0;
    response_delay = 10000000;
    assert(text_send(h, long_text) == ESP_ERR_TIMEOUT && sends == 12);
    free(long_text);
    reset();
    const claw_im_gateway_control_t expired = {.deadline_us = now - 1};
    assert(claw_im_wechat_api_send_text(h, &(claw_im_gateway_message_t) {
        .chat_id = "chat", .message = "hello", .control = &expired
    }, NULL) == ESP_ERR_TIMEOUT && !calls);
    bool complete = false;
    for (int point = 0; point < 160; point++) {
        reset();
        budget = point;
        allocation_failed = false;
        esp_err_t err = text_send(h, "allocation test");
        budget = -1;
        assert(sends <= 1);
        if (allocation_failed) {
            assert(err != ESP_OK);
        } else {
            assert(err == ESP_OK);
            complete = true;
            break;
        }
    }
    assert(complete);
    char path[256];
    snprintf(path, sizeof(path), "%s/image.bin", argv[1]);
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite("seventeen bytes!!", 1, 17, f) == 17);
    fclose(f);
    claw_im_gateway_media_t media = {.chat_id = "chat", .path = path, .caption = "caption", .control = &control};
    reset();
    assert(claw_im_wechat_api_send_image(h, &media, NULL) == ESP_OK && negotiations == 1 && uploads == 1 &&
           sends == 2 && history[0] == 2 && history[1] == 1);
    for (int m = UPLOAD_FAIL; m <= BAD_UPLOAD_URL; m++) {
        reset();
        mode = m;
        assert(claw_im_wechat_api_send_image(h, &media, NULL) != ESP_OK);
        assert(sends < 2);
    }
    complete = false;
    for (int point = 0; point < 320; point++) {
        reset();
        budget = point;
        allocation_failed = false;
        esp_err_t err = claw_im_wechat_api_send_image(h, &media, NULL);
        budget = -1;
        assert(negotiations <= 1 && uploads <= 1 && sends <= 2);
        if (allocation_failed) {
            assert(err != ESP_OK);
        } else {
            assert(err == ESP_OK);
            complete = true;
            break;
        }
    }
    assert(complete);
    reset();
    claw_im_wechat_api_handle_t second = create("two");
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, poll_concurrently, second));
    for (int i = 0; i < 8; i++) {
        assert(text_send(h, "hi") == ESP_OK);
    }
    pthread_join(worker, NULL);
    assert(polls == 8 && sends == 8);
    claw_im_wechat_api_delete(second);
    reset();
    cJSON *result = NULL;
    assert(claw_im_wechat_api_poll(h, "", 55001, NULL, &result) == ESP_ERR_INVALID_ARG && !calls && !result);
    assert(claw_im_wechat_api_poll(h, "cursor", 1000, NULL, &result) == ESP_OK);
    cJSON_Delete(result);
    reset();
    mode = LARGE_ID_REPLY;
    assert(claw_im_wechat_api_poll(h, "cursor", 1000, NULL, &result) == ESP_OK);
    const char *ids[] = {"9007199254740992", "9007199254740993", "18446744073709551615"};
    for (unsigned i = 0; i < sizeof(ids) / sizeof(*ids); i++) {
        cJSON *msg = cJSON_GetArrayItem(cJSON_GetObjectItem(result, "msgs"), i);
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(msg, "message_id"));
        assert(id && !strcmp(id, ids[i]));
    }
    cJSON_Delete(result);
    claw_im_wechat_api_handle_t invalid = NULL;
    assert(claw_im_wechat_api_create(&(claw_im_wechat_api_config_t) {
        .token = "one\r\n"
    }, &invalid) ==
    ESP_ERR_INVALID_ARG &&
    !invalid);
    assert(claw_im_wechat_api_create(&(claw_im_wechat_api_config_t) {
        .base_url = "http://api.test"
    }, &invalid) ==
    ESP_ERR_INVALID_ARG &&
    !invalid);
    invalid = create("");
    assert(text_send(invalid, "hi") == ESP_ERR_INVALID_STATE);
    claw_im_wechat_api_delete(invalid);
    claw_im_wechat_api_delete(h);
    free(text);
    unlink(path);
    assert(!active);
    puts("WeChat API tests passed");
    return 0;
}
