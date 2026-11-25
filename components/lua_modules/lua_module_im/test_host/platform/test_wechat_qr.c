/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_im_wechat_qr.h"
#include "wechat_api.h"
#include "claw_task.h"
#include "esp_http_client.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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

static atomic_int active, begins, polls, mode, block_kind, worker_count;
static atomic_bool blocked, release_http, fail_task;
static atomic_llong time_bias;
int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000 + atomic_load(&time_bias);
}

const char *esp_err_to_name(esp_err_t e)
{
    (void)e;
    return "host-error";
}

uint32_t esp_random(void)
{
    static atomic_uint v = 1;
    return atomic_fetch_add(&v, 1);
}

static pthread_t workers[32];
static unsigned threads;
typedef struct {
    TaskFunction_t fn;
    void *ctx;
} work_t;
static void cleanup(void *arg)
{
    free(arg);
    atomic_fetch_sub(&worker_count, 1);
}

static void *work(void *arg)
{
    work_t *w = arg;
    pthread_cleanup_push(cleanup, arg);
    w->fn(w->ctx);
    pthread_cleanup_pop(1);
    return NULL;
}

BaseType_t claw_task_create(const claw_task_config_t *c, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    assert(!out && c->stack_size >= 6144);
    if (atomic_load(&fail_task)) {
        return 0;
    }
    work_t *w = __real_malloc(sizeof(*w));
    assert(w);
    *w = (work_t) {
        fn, arg
    };
    atomic_fetch_add(&worker_count, 1);
    assert(threads < 32 && !pthread_create(&workers[threads++], NULL, work, w));
    return pdPASS;
}

void claw_task_delete(TaskHandle_t task)
{
    assert(!task);
    pthread_exit(NULL);
}

static void join_workers(void)
{
    for (unsigned i = 0; i < threads; i++) {
        assert(!pthread_join(workers[i], NULL));
    }
    threads = 0;
    assert(!atomic_load(&worker_count) && !atomic_load(&active));
}

enum { GOOD, EXPIRED, REDIRECT, BAD_REDIRECT, MISSING_TOKEN, DUP_TOKEN, BAD_TOKEN, TIMEOUT, BAD_CODE };
struct host_http_t {
    esp_http_client_config_t config;
    bool complete, closed;
};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c)
{
    assert(c->disable_auto_redirect && c->crt_bundle_attach && c->method == HTTP_METHOD_GET);
    assert(c->timeout_ms > 0 && c->timeout_ms <= (strstr(c->url, "get_qrcode_status") ? 35000 : 2000));
    esp_http_client_handle_t h = __real_calloc(1, sizeof(*h));
    assert(h);
    h->config = *c;
    atomic_fetch_add(&active, 1);
    return h;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t h)
{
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

esp_err_t esp_http_client_set_header(esp_http_client_handle_t h, const char *key, const char *value)
{
    (void)h;
    assert(value && *value);
    assert(strcmp(key, "Authorization") && strcmp(key, "AuthorizationType"));
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t h, int size)
{
    (void)h;
    assert(!size);
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t h, const char *bytes, int size)
{
    (void)h;
    (void)bytes;
    (void)size;
    abort();
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h)
{
    bool begin = strstr(h->config.url, "get_bot_qrcode"), two = strstr(h->config.url, "/two/");
    int n = atomic_fetch_add(begin ? &begins : &polls, 1) + 1;
    int kind = begin ? 1 : 2;
    if (atomic_compare_exchange_strong(&block_kind, &kind, 0)) {
        atomic_store(&blocked, true);
        while (!atomic_load(&release_http)) {
            usleep(1000);    // SDK can outlast the host's stop deadline.
        }
    }
    const char *reply;
    if (begin) {
        reply = "{\"qrcode\":\"code+/?&\",\"qrcode_img_content\":\"https://qr.test/image\"}";
    } else {
        assert(strstr(h->config.url, "qrcode=code%2B%2F%3F%26"));
        reply = two ? "{\"status\":\"confirmed\",\"bot_token\":\"two-token\",\"ilink_bot_id\":\"bot-two\"}"
                : "{\"status\":\"confirmed\",\"bot_token\":\"one-token\",\"ilink_bot_id\":\"bot-one\",\"ilink_user_"
                "id\":\"user-one\"}";
    }
    int fault = atomic_load(&mode);
    if (begin && fault == BAD_CODE) {
        reply = "{\"qrcode\":false,\"qrcode_img_content\":\"qr\"}";
    }
    if (!begin && fault == EXPIRED) {
        reply = "{\"status\":\"expired\"}";
    }
    if (!begin && fault == BAD_REDIRECT) {
        reply = "{\"status\":\"scaned_but_redirect\",\"redirect_host\":\"evil.test/path\"}";
    }
    if (!begin && fault == MISSING_TOKEN) {
        reply = "{\"status\":\"confirmed\",\"ilink_bot_id\":\"bot\"}";
    }
    if (!begin && fault == DUP_TOKEN) {
        reply = "{\"status\":\"confirmed\",\"bot_token\":\"one\",\"bot_token\":\"two\",\"ilink_bot_id\":\"bot\"}";
    }
    if (!begin && fault == BAD_TOKEN) {
        reply = "{\"status\":\"confirmed\",\"bot_token\":\"a\\r\\nb\",\"ilink_bot_id\":\"bot\"}";
    }
    if (!begin && fault == REDIRECT) {
        if (n == 1) {
            reply = "{\"status\":\"wait\"}";
        } else if (n == 2) {
            reply = "{\"status\":\"scanned\"}";
        } else if (n == 3) {
            reply = "{\"status\":\"scaned_but_redirect\",\"redirect_host\":\"redirect.test\"}";
        } else {
            assert(strstr(h->config.url, "https://redirect.test/"));
        }
    }
    if (!begin && fault == TIMEOUT && n == 1) {
        // A socket timeout does not itself expire a five-minute QR code.
        atomic_fetch_add(&time_bias, 36000000);
        return -1;
    }
    esp_http_client_event_t e = {.client = h,
                                 .user_data = h->config.user_data,
                                 .event_id = HTTP_EVENT_ON_DATA,
                                 .data = (void *)reply,
                                 .data_len = (int)strlen(reply)
                                };
    (void)h->config.event_handler(&e);
    h->complete = true;
    return strlen(reply);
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
    (void)h;
    return 200;
}

static void reset(void)
{
    assert(!atomic_load(&active) && !atomic_load(&worker_count));
    mode = GOOD;
    begins = polls = block_kind = 0;
    blocked = release_http = fail_task = false;
    time_bias = 0;
}

static claw_im_wechat_qr_handle_t create(const char *base)
{
    claw_im_wechat_qr_handle_t h = NULL;
    assert(claw_im_wechat_qr_create(&(claw_im_wechat_qr_config_t) {
        .base_url = base
    }, &h) == ESP_OK);
    return h;
}

static void wait_blocked(void)
{
    for (int i = 0; i < 6000 && !atomic_load(&blocked); i++) {
        usleep(1000);
    }
    assert(atomic_load(&blocked));
}

static void status(claw_im_wechat_qr_handle_t h, const char *expected, claw_im_wechat_qr_status_t *s)
{
    for (int i = 0; i < 6500; i++) {
        assert(claw_im_wechat_qr_get_status(h, s) == ESP_OK);
        if (!strcmp(s->status, expected)) {
            return;
        }
        usleep(1000);
    }
    fprintf(stderr, "expected %s, got %s\n", expected, s->status);
    abort();
}

static void dispose(claw_im_wechat_qr_handle_t h)
{
    assert(claw_im_wechat_qr_stop(h, 1000) == ESP_OK);
    assert(claw_im_wechat_qr_delete(h) == ESP_OK);
}

int main(void)
{
    claw_im_wechat_qr_status_t *s = malloc(sizeof(*s));
    assert(s);
    // QR GET endpoints never attach the stored messaging token; arguments and parent deadlines still apply.
    claw_im_wechat_api_handle_t api = NULL;
    assert(claw_im_wechat_api_create(
    &(claw_im_wechat_api_config_t) {
        .token = "secret", .base_url = "https://api.test/one"
    }, &api) == ESP_OK);
    cJSON *result = NULL;
    assert(claw_im_wechat_api_get_qrcode(api, NULL, &result) == ESP_OK);
    cJSON_Delete(result);
    assert(claw_im_wechat_api_get_qr_status(api, "http://bad.test", "code", NULL, &result) == ESP_ERR_INVALID_ARG &&
           !result);
    claw_im_gateway_control_t expired = {.deadline_us = esp_timer_get_time() - 1};
    assert(claw_im_wechat_api_get_qrcode(api, &expired, &result) == ESP_ERR_TIMEOUT && !result);
    int failed = 0;
    for (int i = 0; i < 50; i++) {
        budget = i;
        allocation_failed = false;
        esp_err_t err = claw_im_wechat_api_get_qrcode(api, NULL, &result);
        budget = -1;
        if (allocation_failed) {
            assert(err != ESP_OK && !result);
            failed++;
        } else {
            assert(err == ESP_OK);
            cJSON_Delete(result);
        }
        assert(!atomic_load(&active));
    }
    assert(failed > 10);
    claw_im_wechat_api_delete(api);
    for (int i = 0; i < 9; i++) {
        claw_im_wechat_qr_handle_t h = NULL;
        budget = i;
        allocation_failed = false;
        esp_err_t err = claw_im_wechat_qr_create(&(claw_im_wechat_qr_config_t) {
            0
        }, &h);
        budget = -1;
        if (allocation_failed) {
            assert(err != ESP_OK && !h);
        } else {
            assert(err == ESP_OK);
            dispose(h);
        }
    }
    reset();
    claw_im_wechat_qr_handle_t h = create("https://api.test/one");
    fail_task = true;
    assert(claw_im_wechat_qr_start_login(h, NULL, false) == ESP_ERR_NO_MEM);
    status(h, "error", s);
    assert(!s->active);
    fail_task = false;
    block_kind = 1;
    assert(claw_im_wechat_qr_start_login(h, "account", false) == ESP_OK);
    wait_blocked();
    status(h, "starting", s);
    char key[64];
    strcpy(key, s->session_key);
    assert(claw_im_wechat_qr_start_login(h, NULL, false) == ESP_OK);
    status(h, "starting", s);
    assert(!strcmp(key, s->session_key));
    assert(claw_im_wechat_qr_start_login(h, NULL, true) == ESP_OK);
    status(h, "starting", s);
    assert(strcmp(key, s->session_key) && !s->token[0]);
    release_http = true;
    status(h, "confirmed", s);
    assert(atomic_load(&begins) == 2 && !strcmp(s->token, "one-token"));
    dispose(h);
    join_workers();
    reset();
    h = create("https://api.test/one");
    block_kind = 2;
    assert(claw_im_wechat_qr_start_login(h, NULL, false) == ESP_OK);
    wait_blocked();
    assert(claw_im_wechat_qr_cancel_login(h) == ESP_OK);
    status(h, "cancelled", s);
    assert(!s->active && !s->completed && !s->token[0]);
    assert(claw_im_wechat_qr_start_login(h, NULL, false) == ESP_OK);
    status(h, "starting", s);
    release_http = true;
    status(h, "confirmed", s);
    assert(atomic_load(&begins) == 2 && atomic_load(&polls) == 2);
    dispose(h);
    join_workers();
    reset();
    h = create(NULL);
    block_kind = 1;
    assert(claw_im_wechat_qr_start_login(h, NULL, false) == ESP_OK);
    wait_blocked();
    assert(claw_im_wechat_qr_stop(h, 10) == ESP_ERR_TIMEOUT);
    assert(claw_im_wechat_qr_delete(h) == ESP_ERR_INVALID_STATE);
    assert(claw_im_wechat_qr_start_login(h, NULL, true) == ESP_ERR_INVALID_STATE);
    release_http = true;
    dispose(h);
    join_workers();
    const int scenarios[] = {EXPIRED, REDIRECT, BAD_REDIRECT, MISSING_TOKEN, DUP_TOKEN, BAD_TOKEN, TIMEOUT, BAD_CODE};
    for (unsigned i = 0; i < sizeof(scenarios) / sizeof(*scenarios); i++) {
        reset();
        mode = scenarios[i];
        h = create("https://api.test/one");
        assert(claw_im_wechat_qr_start_login(h, NULL, false) == ESP_OK);
        const char *expected = mode == EXPIRED                       ? "expired"
                               : mode == REDIRECT || mode == TIMEOUT ? "confirmed"
                               : "error";
        status(h, expected, s);
        assert(!s->active);
        if (mode == REDIRECT) {
            assert(!strcmp(s->base_url, "https://redirect.test"));
        }
        if (mode == TIMEOUT) {
            assert(atomic_load(&begins) == 1);
        }
        if (mode == EXPIRED) {
            assert(atomic_load(&begins) == 3);
        }
        if (!strcmp(expected, "error")) {
            assert(!s->token[0] && !s->completed);
        }
        dispose(h);
        join_workers();
    }
    reset();
    h = create("https://api.test/one");
    claw_im_wechat_qr_handle_t two = create("https://api.test/two");
    assert(claw_im_wechat_qr_start_login(h, NULL, false) == ESP_OK);
    assert(claw_im_wechat_qr_start_login(two, NULL, false) == ESP_OK);
    status(h, "confirmed", s);
    assert(!strcmp(s->token, "one-token"));
    dispose(h);
    status(two, "confirmed", s);
    assert(!strcmp(s->token, "two-token") && !strcmp(s->base_url, "https://api.test/two"));
    dispose(two);
    join_workers();
    free(s);
    puts("WeChat QR lifecycle/generation tests passed");
}
