/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Real gateway callbacks on independent POSIX tasks; no capability registry stub.
#include "claw_im_gateway.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { IDLE, BLOCK_SEND, BLOCK_READY, BLOCK_INBOUND, NESTED_OUTER, NESTED_INNER };
typedef struct {
    claw_im_gateway_handle_t gateway, other;
    atomic_bool entered, released, ready;
    int mode;
    size_t calls, bytes, inbound_calls;
    char last_text[64];
} backend_t;

int64_t esp_timer_get_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static void pause_callback(backend_t *b, int mode)
{
    if (b->mode != mode) {
        return;
    }
    atomic_store(&b->entered, true);
    while (!atomic_load(&b->released)) {
        usleep(1000);
    }
}

static void wait_entered(backend_t *b)
{
    while (!atomic_load(&b->entered)) {
        usleep(1000);
    }
}

static bool ready(void *ctx)
{
    backend_t *b = ctx;
    pause_callback(b, BLOCK_READY);
    return atomic_load(&b->ready);
}

static esp_err_t send_message(const claw_im_gateway_message_t *message, void *ctx)
{
    backend_t *b = ctx;
    ++b->calls;
    b->bytes = strlen(message->message);
    snprintf(b->last_text, sizeof(b->last_text), "%s", message->message);
    assert(claw_im_gateway_stop(b->gateway, 0) == ESP_ERR_INVALID_STATE);
    assert(claw_im_gateway_drain_platform(b->gateway, message->channel, 0) == ESP_ERR_INVALID_STATE);
    assert(claw_im_gateway_unregister_platform(b->gateway, message->channel) == ESP_ERR_INVALID_STATE);
    pause_callback(b, BLOCK_SEND);
    if (b->mode == NESTED_OUTER) {
        assert(claw_im_gateway_send_message(b->other, message) == ESP_OK);
    }
    if (b->mode == NESTED_INNER) {
        assert(claw_im_gateway_stop(b->other, 0) == ESP_ERR_INVALID_STATE);
    }
    return ESP_OK;
}

static esp_err_t send_file(const claw_im_gateway_media_t *media, void *ctx)
{
    backend_t *b = ctx;
    ++b->calls;
    assert(!strcmp(media->path, "/system/test.txt"));
    return ESP_FAIL;
}

static esp_err_t inbound(const claw_im_gateway_inbound_event_t *event, void *ctx)
{
    backend_t *b = ctx;
    ++b->inbound_calls;
    assert(claw_im_gateway_channel_is_available(b->gateway, event->channel));
    assert(claw_im_gateway_stop(b->gateway, 0) == ESP_ERR_INVALID_STATE);
    pause_callback(b, BLOCK_INBOUND);
    return ESP_FAIL;
}

static void create(backend_t *b, size_t capacity)
{
    claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    config.max_platforms = capacity;
    config.inbound_handler = inbound;
    config.inbound_user_ctx = b;
    assert(claw_im_gateway_create(&config, &b->gateway) == ESP_OK);
    atomic_init(&b->ready, true);
    atomic_init(&b->entered, false);
    atomic_init(&b->released, false);
}

static void register_backend(backend_t *b, const char *channel)
{
    const claw_im_gateway_platform_ops_t ops = {.is_ready = ready, .send_message = send_message,
                                                .send_file = send_file
                                               };
    const claw_im_gateway_platform_config_t config = {.channel = channel, .ops = &ops, .user_ctx = b};
    assert(claw_im_gateway_register_platform(b->gateway, &config) == ESP_OK);
}

static void enable(backend_t *b, const char *channel)
{
    assert(claw_im_gateway_set_platform_enabled(b->gateway, channel, true) == ESP_OK);
}

static const claw_im_gateway_message_t message = {.channel = "one", .chat_id = "chat", .message = "hello"};
static const claw_im_gateway_inbound_event_t event = {
    .source = "test", .channel = "one", .chat_id = "chat", .message_id = "id", .text = "hello"
};
static void destroy(backend_t *b)
{
    assert(claw_im_gateway_stop(b->gateway, 0) == ESP_OK);
    assert(claw_im_gateway_delete(b->gateway) == ESP_ERR_INVALID_STATE);
    assert(claw_im_gateway_unregister_platform(b->gateway, "one") == ESP_OK);
    assert(claw_im_gateway_delete(b->gateway) == ESP_OK);
    b->gateway = NULL;
}

static bool cancelled(void *ctx)
{
    return *(bool *)ctx;
}

static void control(void)
{
    backend_t b = {0};
    create(&b, 1); register_backend(&b, "one"); enable(&b, "one");
    bool stop = true;
    claw_im_gateway_control_t execution = {.stop_requested = cancelled, .ctx = &stop};
    claw_im_gateway_message_t request = message; request.control = &execution;
    assert(claw_im_gateway_send_message(b.gateway, &request) == CLAW_IM_ERR_CANCELLED);
    assert(claw_im_gateway_remaining_ms(&execution, 1000) == 0);
    stop = false; execution.deadline_us = esp_timer_get_time() - 1;
    assert(claw_im_gateway_send_message(b.gateway, &request) == ESP_ERR_TIMEOUT);
    assert(claw_im_gateway_remaining_ms(&execution, 1000) == 0);
    assert(!b.calls);
    execution.deadline_us = esp_timer_get_time() + 1000000;
    assert(claw_im_gateway_send_message(b.gateway, &request) == ESP_OK);
    assert(claw_im_gateway_remaining_ms(&execution, 10) == 10);
    destroy(&b);
}

static void basics(void)
{
    backend_t b = {0}, isolated = {0};
    create(&b, 1);
    create(&isolated, 1);
    char name[] = "one";
    register_backend(&b, name);
    name[0] = 'X';
    register_backend(&b, "one"); // identical registrations do not change admission.
    assert(!claw_im_gateway_channel_is_available(b.gateway, "one"));
    assert(claw_im_gateway_send_message(b.gateway, &message) == ESP_ERR_INVALID_STATE);
    assert(claw_im_gateway_publish_inbound(b.gateway, &event) == ESP_ERR_INVALID_STATE);
    assert(claw_im_gateway_send_message(isolated.gateway, &message) == ESP_ERR_NOT_FOUND);
    const claw_im_gateway_platform_ops_t ops = {.send_message = send_message};
    claw_im_gateway_platform_config_t config = {.channel = "two", .ops = &ops, .user_ctx = &b};
    assert(claw_im_gateway_register_platform(b.gateway, &config) == ESP_ERR_NO_MEM);
    config.channel = "one";
    assert(claw_im_gateway_register_platform(b.gateway, &config) == ESP_ERR_INVALID_STATE);
    enable(&b, "one");
    atomic_store(&b.ready, false);
    assert(!claw_im_gateway_channel_is_available(b.gateway, "one"));
    assert(claw_im_gateway_send_message(b.gateway, &message) == ESP_ERR_INVALID_STATE);
    atomic_store(&b.ready, true);
    assert(claw_im_gateway_send_message(b.gateway, &message) == ESP_OK && b.calls == 1);
    assert(claw_im_gateway_publish_inbound(b.gateway, &event) == ESP_FAIL && b.inbound_calls == 1);
    char *text = malloc(65538);
    assert(text);
    memset(text, 'x', 65537);
    text[65536] = 0;
    claw_im_gateway_message_t large = message;
    large.message = text;
    assert(claw_im_gateway_send_message(b.gateway, &large) == ESP_OK && b.bytes == 65536);
    text[65536] = 'x'; text[65537] = 0;
    assert(claw_im_gateway_send_message(b.gateway, &large) == ESP_ERR_INVALID_ARG);
    free(text);
    claw_im_gateway_media_t media = {.channel = "one", .chat_id = "chat", .path = "/system/test.txt"};
    assert(claw_im_gateway_send_image(b.gateway, &media) == ESP_ERR_NOT_SUPPORTED);
    assert(claw_im_gateway_send_file(b.gateway, &media) == ESP_FAIL);
    media.path = NULL;
    assert(claw_im_gateway_send_file(b.gateway, &media) == ESP_ERR_INVALID_ARG);
    large = message; large.chat_id = "";
    assert(claw_im_gateway_send_message(b.gateway, &large) == ESP_ERR_INVALID_ARG);
    claw_im_gateway_inbound_event_t invalid = event; invalid.message_id = NULL;
    assert(claw_im_gateway_publish_inbound(b.gateway, &invalid) == ESP_ERR_INVALID_ARG);
    assert(claw_im_gateway_send_message(NULL, &message) == ESP_ERR_INVALID_ARG);
    assert(claw_im_gateway_delete(b.gateway) == ESP_ERR_INVALID_STATE);
    assert(claw_im_gateway_stop(isolated.gateway, 0) == ESP_OK);
    assert(claw_im_gateway_delete(isolated.gateway) == ESP_OK);
    destroy(&b);
}

static void *call(void *arg)
{
    backend_t *b = arg;
    if (b->mode == BLOCK_READY) {
        assert(claw_im_gateway_channel_is_available(b->gateway, "one"));
    } else if (b->mode == BLOCK_INBOUND) {
        assert(claw_im_gateway_publish_inbound(b->gateway, &event) == ESP_FAIL);
    } else {
        assert(claw_im_gateway_send_message(b->gateway, &message) == ESP_OK);
    }
    return NULL;
}

static void leases(void)
{
    for (int mode = BLOCK_SEND; mode <= BLOCK_INBOUND; ++mode) {
        backend_t b = {.mode = mode};
        create(&b, 2);
        register_backend(&b, "one"); enable(&b, "one");
        pthread_t thread;
        assert(!pthread_create(&thread, NULL, call, &b));
        wait_entered(&b);
        assert(claw_im_gateway_unregister_platform(b.gateway, "one") == ESP_ERR_INVALID_STATE);
        if (mode == BLOCK_SEND) {
            assert(claw_im_gateway_send_message(b.gateway, &message) == ESP_ERR_INVALID_STATE);
            backend_t second = {.gateway = b.gateway};
            atomic_init(&second.ready, true);
            register_backend(&second, "two"); enable(&second, "two");
            claw_im_gateway_message_t other = message; other.channel = "two";
            assert(claw_im_gateway_send_message(b.gateway, &other) == ESP_OK);
            assert(claw_im_gateway_unregister_platform(b.gateway, "two") == ESP_OK);
        }
        assert(claw_im_gateway_drain_platform(b.gateway, "one", 1) == ESP_ERR_TIMEOUT);
        assert(!claw_im_gateway_channel_is_available(b.gateway, "one"));
        assert(claw_im_gateway_send_message(b.gateway, &message) == ESP_ERR_INVALID_STATE);
        assert(claw_im_gateway_stop(b.gateway, 1) == ESP_ERR_TIMEOUT);
        assert(claw_im_gateway_set_platform_enabled(b.gateway, "one", true) == ESP_ERR_INVALID_STATE);
        atomic_store(&b.released, true);
        assert(!pthread_join(thread, NULL));
        const claw_im_gateway_platform_ops_t ops = {.send_message = send_message};
        const claw_im_gateway_platform_config_t config = {.channel = "two", .ops = &ops};
        assert(claw_im_gateway_register_platform(b.gateway, &config) == ESP_ERR_INVALID_STATE);
        destroy(&b);
    }
}

static void nested(void)
{
    backend_t a = {.mode = NESTED_OUTER}, b = {.mode = NESTED_INNER};
    create(&a, 1); create(&b, 1);
    a.other = b.gateway; b.other = a.gateway;
    register_backend(&a, "one"); register_backend(&b, "one");
    enable(&a, "one"); enable(&b, "one");
    assert(claw_im_gateway_send_message(a.gateway, &message) == ESP_OK);
    assert(claw_im_gateway_channel_is_available(a.gateway, "one"));
    assert(claw_im_gateway_channel_is_available(b.gateway, "one"));
    destroy(&b); destroy(&a);
}

typedef struct {
    claw_im_gateway_handle_t gateway;
    atomic_uint count;
    esp_err_t result[2];
} completions_t;
static void sent(esp_err_t result, void *ctx)
{
    completions_t *done = ctx;
    assert(claw_im_gateway_stop(done->gateway, 0) == ESP_ERR_INVALID_STATE);
    unsigned index = atomic_load(&done->count);
    assert(index < 2);
    done->result[index] = result;
    atomic_fetch_add(&done->count, 1);
}

static void asynchronous(void)
{
    for (unsigned stop = 0; stop < 2; ++stop) {
        backend_t b = {.mode = BLOCK_SEND};
        claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
        config.max_platforms = 1;
        config.max_send_requests = 2;
        assert(claw_im_gateway_create(&config, &b.gateway) == ESP_OK);
        atomic_init(&b.ready, true);
        register_backend(&b, "one"); enable(&b, "one");
        completions_t done = {.gateway = b.gateway};
        assert(claw_im_gateway_send_message_async(b.gateway, &message, sent, &done) == ESP_OK);
        wait_entered(&b);
        assert(claw_im_gateway_try_send_message_async(b.gateway, &message, sent, &done) == ESP_ERR_NOT_FINISHED);
        assert(!atomic_load(&done.count));
        char text[] = "owned message";
        claw_im_gateway_message_t queued = message;
        queued.message = text;
        assert(claw_im_gateway_send_message_async(b.gateway, &queued, sent, &done) == ESP_OK);
        memset(text, 'x', sizeof(text) - 1);
        assert(claw_im_gateway_send_message_async(b.gateway, &message, sent, &done) == ESP_ERR_NO_MEM);
        assert(claw_im_gateway_unregister_platform(b.gateway, "one") == ESP_ERR_INVALID_STATE);
        assert(claw_im_gateway_send_message(b.gateway, &message) == ESP_ERR_INVALID_STATE);
        if (stop) {
            assert(claw_im_gateway_stop(b.gateway, 1) == ESP_ERR_TIMEOUT);
            assert(claw_im_gateway_delete(b.gateway) == ESP_ERR_INVALID_STATE);
        }
        atomic_store(&b.released, true);
        int64_t deadline = esp_timer_get_time() + 3000000;
        while (atomic_load(&done.count) != 2 && esp_timer_get_time() < deadline) {
            usleep(1000);
        }
        assert(atomic_load(&done.count) == 2);
        assert(done.result[0] == ESP_OK);
        assert(done.result[1] == (stop ? CLAW_IM_ERR_CANCELLED : ESP_OK));
        assert(b.calls == (stop ? 1 : 2));
        if (!stop) {
            assert(!strcmp(b.last_text, "owned message"));
        }
        assert(claw_im_gateway_stop(b.gateway, 3000) == ESP_OK);
        destroy(&b);
    }
    backend_t b = {0};
    claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    config.max_platforms = 1;
    config.max_send_bytes = 1;
    assert(claw_im_gateway_create(&config, &b.gateway) == ESP_OK);
    atomic_init(&b.ready, true);
    register_backend(&b, "one"); enable(&b, "one");
    completions_t done = {.gateway = b.gateway};
    assert(claw_im_gateway_send_message_async(b.gateway, &message, sent, &done) == ESP_ERR_NO_MEM);
    assert(claw_im_gateway_send_message(b.gateway, &message) == ESP_ERR_NO_MEM);
    assert(atomic_load(&done.count) == 0 && b.calls == 0);
    destroy(&b);
}

static void platform_isolation(void)
{
    backend_t slow = {.mode = BLOCK_SEND}, fast = {0};
    create(&slow, 2);
    fast.gateway = slow.gateway;
    atomic_init(&fast.ready, true);
    register_backend(&slow, "one"); enable(&slow, "one");
    register_backend(&fast, "two"); enable(&fast, "two");
    completions_t a = {.gateway = slow.gateway}, b = {.gateway = slow.gateway};
    assert(claw_im_gateway_send_message_async(slow.gateway, &message, sent, &a) == ESP_OK);
    wait_entered(&slow);
    // A second same-platform request at the queue head cannot block platform two.
    assert(claw_im_gateway_send_message_async(slow.gateway, &message, sent, &a) == ESP_OK);
    claw_im_gateway_message_t other = message;
    other.channel = "two";
    assert(claw_im_gateway_send_message_async(slow.gateway, &other, sent, &b) == ESP_OK);
    int64_t until = esp_timer_get_time() + 1000000;
    while (!atomic_load(&b.count) && esp_timer_get_time() < until) {
        usleep(1000);
    }
    assert(atomic_load(&b.count) == 1 && !atomic_load(&a.count));
    assert(b.result[0] == ESP_OK);
    atomic_store(&slow.released, true);
    assert(claw_im_gateway_stop(slow.gateway, 3000) == ESP_OK);
    assert(atomic_load(&a.count) == 2);
    assert(claw_im_gateway_unregister_platform(slow.gateway, "two") == ESP_OK);
    destroy(&slow);
}

int main(void)
{
    claw_im_gateway_handle_t handle = NULL;
    claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    config.max_platforms = 33;
    assert(claw_im_gateway_create(&config, &handle) == ESP_ERR_INVALID_ARG);
    config.max_platforms = 0;
    assert(claw_im_gateway_create(&config, &handle) == ESP_ERR_INVALID_ARG);
    assert(claw_im_gateway_drain_platform(NULL, "one", 0) == ESP_ERR_INVALID_ARG);
    assert(claw_im_gateway_delete(NULL) == ESP_OK);
    basics(); leases(); nested(); control(); asynchronous(); platform_isolation();
    puts("gateway ownership/admission/leases/stop/reentry tests: PASS");
}
