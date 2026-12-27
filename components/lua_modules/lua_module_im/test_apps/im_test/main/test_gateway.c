/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Real gateway callbacks on independent tasks; no capability registry stub.
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_im_gateway.h"
#include "esp_timer.h"
#include "im_test.h"
#include "unity.h"

#define GATEWAY_MAX_TEXT_BYTES  65536
#define GATEWAY_WAIT_US         3000000
#define GATEWAY_ISOLATION_US    1000000
#define GATEWAY_STOP_MS         3000

enum { IDLE, BLOCK_SEND, BLOCK_READY, BLOCK_INBOUND, NESTED_OUTER, NESTED_INNER };

typedef struct {
    claw_im_gateway_handle_t gateway, other;
    atomic_bool entered, released, ready;
    int mode;
    size_t calls, bytes, inbound_calls;
    char last_text[64];
} backend_t;

typedef struct {
    claw_im_gateway_handle_t gateway;
    atomic_uint count;
    esp_err_t result[2];
} completions_t;

static const claw_im_gateway_message_t s_message = {.channel = "one", .chat_id = "chat", .message = "hello"};
static const claw_im_gateway_inbound_event_t s_event = {
    .source = "test", .channel = "one", .chat_id = "chat", .message_id = "id", .text = "hello"
};

// Callbacks run on gateway workers or caller tasks; assert() instead of Unity.
static void pause_callback(backend_t *b, int mode)
{
    if (b->mode != mode) {
        return;
    }
    atomic_store(&b->entered, true);
    while (!atomic_load(&b->released)) {
        im_test_sleep_ms(1);
    }
}

static void wait_entered(backend_t *b)
{
    while (!atomic_load(&b->entered)) {
        im_test_sleep_ms(1);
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

static void sent(esp_err_t result, void *ctx)
{
    completions_t *done = ctx;
    assert(claw_im_gateway_stop(done->gateway, 0) == ESP_ERR_INVALID_STATE);
    unsigned index = atomic_load(&done->count);
    assert(index < 2);
    done->result[index] = result;
    atomic_fetch_add(&done->count, 1);
}

static bool cancelled(void *ctx)
{
    return *(bool *)ctx;
}

static void call(void *arg)
{
    backend_t *b = arg;
    if (b->mode == BLOCK_READY) {
        assert(claw_im_gateway_channel_is_available(b->gateway, "one"));
    } else if (b->mode == BLOCK_INBOUND) {
        assert(claw_im_gateway_publish_inbound(b->gateway, &s_event) == ESP_FAIL);
    } else {
        assert(claw_im_gateway_send_message(b->gateway, &s_message) == ESP_OK);
    }
}

static void init_backend(backend_t *b)
{
    atomic_init(&b->ready, true);
    atomic_init(&b->entered, false);
    atomic_init(&b->released, false);
}

static void create(backend_t *b, size_t capacity)
{
    claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    config.max_platforms = capacity;
    config.inbound_handler = inbound;
    config.inbound_user_ctx = b;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&config, &b->gateway));
    init_backend(b);
}

static void register_backend(backend_t *b, const char *channel)
{
    const claw_im_gateway_platform_ops_t ops = {.is_ready = ready, .send_message = send_message, .send_file = send_file};
    const claw_im_gateway_platform_config_t config = {.channel = channel, .ops = &ops, .user_ctx = b};
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_register_platform(b->gateway, &config));
}

static void enable(backend_t *b, const char *channel)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_set_platform_enabled(b->gateway, channel, true));
}

static void destroy(backend_t *b)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(b->gateway, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_delete(b->gateway));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_unregister_platform(b->gateway, "one"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(b->gateway));
    b->gateway = NULL;
}

static void wait_count(completions_t *done, unsigned count, int64_t timeout_us)
{
    int64_t deadline = esp_timer_get_time() + timeout_us;
    while (atomic_load(&done->count) < count && esp_timer_get_time() < deadline) {
        im_test_sleep_ms(1);
    }
}

TEST_CASE("gateway configuration rejects bad capacities and NULL handles", "[im][gateway]")
{
    claw_im_gateway_handle_t handle = NULL;
    claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    config.max_platforms = 33;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_gateway_create(&config, &handle));
    config.max_platforms = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_gateway_create(&config, &handle));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_gateway_drain_platform(NULL, "one", 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(NULL));
}

TEST_CASE("gateway admission, bounds and media dispatch follow platform state", "[im][gateway]")
{
    backend_t b = {0}, isolated = {0};
    create(&b, 1);
    create(&isolated, 1);
    char name[] = "one";
    register_backend(&b, name);
    name[0] = 'X';
    register_backend(&b, "one"); // Identical registrations do not change admission.
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(b.gateway, "one"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_send_message(b.gateway, &s_message));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_publish_inbound(b.gateway, &s_event));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_im_gateway_send_message(isolated.gateway, &s_message));
    const claw_im_gateway_platform_ops_t ops = {.send_message = send_message};
    claw_im_gateway_platform_config_t config = {.channel = "two", .ops = &ops, .user_ctx = &b};
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_gateway_register_platform(b.gateway, &config));
    config.channel = "one";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_register_platform(b.gateway, &config));
    enable(&b, "one");
    atomic_store(&b.ready, false);
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(b.gateway, "one"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_send_message(b.gateway, &s_message));
    atomic_store(&b.ready, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(b.gateway, &s_message));
    TEST_ASSERT_EQUAL(1, b.calls);
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_gateway_publish_inbound(b.gateway, &s_event));
    TEST_ASSERT_EQUAL(1, b.inbound_calls);
    char *text = malloc(GATEWAY_MAX_TEXT_BYTES + 2);
    TEST_ASSERT_NOT_NULL(text);
    memset(text, 'x', GATEWAY_MAX_TEXT_BYTES + 1);
    text[GATEWAY_MAX_TEXT_BYTES] = 0;
    claw_im_gateway_message_t large = s_message;
    large.message = text;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(b.gateway, &large));
    TEST_ASSERT_EQUAL(GATEWAY_MAX_TEXT_BYTES, b.bytes);
    text[GATEWAY_MAX_TEXT_BYTES] = 'x';
    text[GATEWAY_MAX_TEXT_BYTES + 1] = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_gateway_send_message(b.gateway, &large));
    free(text);
    claw_im_gateway_media_t media = {.channel = "one", .chat_id = "chat", .path = "/system/test.txt"};
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, claw_im_gateway_send_image(b.gateway, &media));
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_gateway_send_file(b.gateway, &media));
    media.path = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_gateway_send_file(b.gateway, &media));
    large = s_message;
    large.chat_id = "";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_gateway_send_message(b.gateway, &large));
    claw_im_gateway_inbound_event_t invalid = s_event;
    invalid.message_id = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_gateway_publish_inbound(b.gateway, &invalid));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_gateway_send_message(NULL, &s_message));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_delete(b.gateway));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(isolated.gateway, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(isolated.gateway));
    destroy(&b);
}

TEST_CASE("gateway leases block unregister, drain and stop until callbacks return", "[im][gateway]")
{
    for (int mode = BLOCK_SEND; mode <= BLOCK_INBOUND; ++mode) {
        backend_t b = {.mode = mode};
        create(&b, 2);
        register_backend(&b, "one");
        enable(&b, "one");
        im_test_task_t task;
        im_test_task_start(&task, call, &b);
        wait_entered(&b);
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_unregister_platform(b.gateway, "one"));
        if (mode == BLOCK_SEND) {
            TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_send_message(b.gateway, &s_message));
            backend_t second = {.gateway = b.gateway};
            init_backend(&second);
            register_backend(&second, "two");
            enable(&second, "two");
            claw_im_gateway_message_t other = s_message;
            other.channel = "two";
            TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(b.gateway, &other));
            TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_unregister_platform(b.gateway, "two"));
        }
        TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_gateway_drain_platform(b.gateway, "one", 1));
        TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(b.gateway, "one"));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_send_message(b.gateway, &s_message));
        TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_gateway_stop(b.gateway, 1));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_set_platform_enabled(b.gateway, "one", true));
        atomic_store(&b.released, true);
        im_test_task_join(&task);
        const claw_im_gateway_platform_ops_t ops = {.send_message = send_message};
        const claw_im_gateway_platform_config_t config = {.channel = "two", .ops = &ops};
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_register_platform(b.gateway, &config));
        destroy(&b);
    }
}

TEST_CASE("gateway callbacks may reenter a different gateway", "[im][gateway]")
{
    backend_t a = {.mode = NESTED_OUTER}, b = {.mode = NESTED_INNER};
    create(&a, 1);
    create(&b, 1);
    a.other = b.gateway;
    b.other = a.gateway;
    register_backend(&a, "one");
    register_backend(&b, "one");
    enable(&a, "one");
    enable(&b, "one");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(a.gateway, &s_message));
    TEST_ASSERT_TRUE(claw_im_gateway_channel_is_available(a.gateway, "one"));
    TEST_ASSERT_TRUE(claw_im_gateway_channel_is_available(b.gateway, "one"));
    destroy(&b);
    destroy(&a);
}

TEST_CASE("gateway controls cancel or time out a send before dispatch", "[im][gateway]")
{
    backend_t b = {0};
    create(&b, 1);
    register_backend(&b, "one");
    enable(&b, "one");
    bool stop = true;
    claw_im_gateway_control_t execution = {.stop_requested = cancelled, .ctx = &stop};
    claw_im_gateway_message_t request = s_message;
    request.control = &execution;
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, claw_im_gateway_send_message(b.gateway, &request));
    TEST_ASSERT_EQUAL(0, claw_im_gateway_remaining_ms(&execution, 1000));
    stop = false;
    execution.deadline_us = esp_timer_get_time() - 1;
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_gateway_send_message(b.gateway, &request));
    TEST_ASSERT_EQUAL(0, claw_im_gateway_remaining_ms(&execution, 1000));
    TEST_ASSERT_EQUAL(0, b.calls);
    execution.deadline_us = esp_timer_get_time() + GATEWAY_ISOLATION_US;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(b.gateway, &request));
    TEST_ASSERT_EQUAL(10, claw_im_gateway_remaining_ms(&execution, 10));
    destroy(&b);
}

TEST_CASE("gateway async sends own their text and complete or cancel on stop", "[im][gateway]")
{
    for (unsigned stop = 0; stop < 2; ++stop) {
        backend_t b = {.mode = BLOCK_SEND};
        claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
        config.max_platforms = 1;
        config.max_send_requests = 2;
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&config, &b.gateway));
        init_backend(&b);
        register_backend(&b, "one");
        enable(&b, "one");
        completions_t done = {.gateway = b.gateway};
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message_async(b.gateway, &s_message, sent, &done));
        wait_entered(&b);
        TEST_ASSERT_EQUAL(ESP_ERR_NOT_FINISHED, claw_im_gateway_try_send_message_async(b.gateway, &s_message, sent, &done));
        TEST_ASSERT_EQUAL(0, atomic_load(&done.count));
        char text[] = "owned message";
        claw_im_gateway_message_t queued = s_message;
        queued.message = text;
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message_async(b.gateway, &queued, sent, &done));
        memset(text, 'x', sizeof(text) - 1);
        TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_gateway_send_message_async(b.gateway, &s_message, sent, &done));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_unregister_platform(b.gateway, "one"));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_send_message(b.gateway, &s_message));
        if (stop) {
            TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_gateway_stop(b.gateway, 1));
            TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_delete(b.gateway));
        }
        atomic_store(&b.released, true);
        wait_count(&done, 2, GATEWAY_WAIT_US);
        TEST_ASSERT_EQUAL(2, atomic_load(&done.count));
        TEST_ASSERT_EQUAL(ESP_OK, done.result[0]);
        TEST_ASSERT_EQUAL(stop ? CLAW_IM_ERR_CANCELLED : ESP_OK, done.result[1]);
        TEST_ASSERT_EQUAL(stop ? 1 : 2, b.calls);
        if (!stop) {
            TEST_ASSERT_EQUAL_STRING("owned message", b.last_text);
        }
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(b.gateway, GATEWAY_STOP_MS));
        destroy(&b);
    }
    backend_t b = {0};
    claw_im_gateway_config_t config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    config.max_platforms = 1;
    config.max_send_bytes = 1;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&config, &b.gateway));
    init_backend(&b);
    register_backend(&b, "one");
    enable(&b, "one");
    completions_t done = {.gateway = b.gateway};
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_gateway_send_message_async(b.gateway, &s_message, sent, &done));
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_gateway_send_message(b.gateway, &s_message));
    TEST_ASSERT_EQUAL(0, atomic_load(&done.count));
    TEST_ASSERT_EQUAL(0, b.calls);
    destroy(&b);
}

TEST_CASE("gateway async queue does not let a slow platform block another", "[im][gateway]")
{
    backend_t slow = {.mode = BLOCK_SEND}, fast = {0};
    create(&slow, 2);
    fast.gateway = slow.gateway;
    init_backend(&fast);
    register_backend(&slow, "one");
    enable(&slow, "one");
    register_backend(&fast, "two");
    enable(&fast, "two");
    completions_t a = {.gateway = slow.gateway}, b = {.gateway = slow.gateway};
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message_async(slow.gateway, &s_message, sent, &a));
    wait_entered(&slow);
    // A second same-platform request at the queue head cannot block platform two.
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message_async(slow.gateway, &s_message, sent, &a));
    claw_im_gateway_message_t other = s_message;
    other.channel = "two";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message_async(slow.gateway, &other, sent, &b));
    wait_count(&b, 1, GATEWAY_ISOLATION_US);
    TEST_ASSERT_EQUAL(1, atomic_load(&b.count));
    TEST_ASSERT_EQUAL(0, atomic_load(&a.count));
    TEST_ASSERT_EQUAL(ESP_OK, b.result[0]);
    atomic_store(&slow.released, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(slow.gateway, GATEWAY_STOP_MS));
    TEST_ASSERT_EQUAL(2, atomic_load(&a.count));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_unregister_platform(slow.gateway, "two"));
    destroy(&slow);
}
