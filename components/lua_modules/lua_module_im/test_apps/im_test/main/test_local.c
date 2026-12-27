/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Concurrent native sends validate callback lifetime, stop budgets and no metadata truncation.
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "claw_im_local.h"
#include "im_test.h"
#include "unity.h"

#define LOCAL_TEXT_BYTES  40000
#define LOCAL_LINK_BYTES  900
#define LOCAL_LABEL_BYTES 120

typedef struct {
    claw_im_gateway_handle_t gateway;
    claw_im_local_handle_t local;
    atomic_uint calls, entered;
    atomic_bool blocked;
    bool fail;
} fixture_t;

typedef struct {
    fixture_t *fixture;
    claw_im_gateway_message_t message;
} sender_t;

// Runs on the sending task; assert() instead of Unity.
static esp_err_t outbound(const claw_im_gateway_message_t *message, void *ctx)
{
    fixture_t *f = ctx;
    assert(!strcmp(message->chat_id, "chat") && !strcmp(message->message_id, "1234"));
    assert(!strcmp(message->event_type, "reply") && strlen(message->message) == LOCAL_TEXT_BYTES);
    assert(strlen(message->link_url) == LOCAL_LINK_BYTES && strlen(message->link_label) == LOCAL_LABEL_BYTES);
    assert(claw_im_local_stop(f->local, 0) == ESP_ERR_INVALID_STATE);
    assert(claw_im_gateway_channel_is_available(f->gateway, message->channel));
    assert(claw_im_local_delete(f->local) == ESP_ERR_INVALID_STATE);
    assert(claw_im_local_register_cb(f->local, NULL, NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_im_local_register_cb(f->local, outbound, f) == ESP_OK);
    atomic_fetch_add(&f->calls, 1);
    atomic_fetch_add(&f->entered, 1);
    while (atomic_load(&f->blocked)) {
        im_test_sleep_ms(1);
    }
    return f->fail ? ESP_FAIL : ESP_OK;
}

static void send(void *ctx)
{
    sender_t *s = ctx;
    assert(claw_im_gateway_send_message(s->fixture->gateway, &s->message) == ESP_OK);
}

static void create(fixture_t *f)
{
    const claw_im_gateway_config_t gateway = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&gateway, &f->gateway));
    const claw_im_local_config_t local = {.gateway = f->gateway};
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_create(&local, &f->local));
}

static void destroy(fixture_t *f)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_stop(f->local, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_delete(f->local));
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(f->gateway, "local"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(f->gateway, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(f->gateway));
}

static char *filled(char value, size_t length)
{
    char *text = malloc(length + 1);
    TEST_ASSERT_NOT_NULL(text);
    memset(text, value, length);
    text[length] = 0;
    return text;
}

TEST_CASE("local provider keeps callbacks alive, drains concurrent sends and rolls back registration", "[im][local]")
{
    fixture_t first = {0}, second = {0};
    create(&first);
    create(&second);
    char *text = filled('x', LOCAL_TEXT_BYTES), *link = filled('u', LOCAL_LINK_BYTES), *label = filled('l', LOCAL_LABEL_BYTES);
    claw_im_gateway_message_t message = {.channel = "web", .chat_id = "chat", .message_id = "1234", .event_type = "reply",
                                         .message = text, .link_url = link, .link_label = label
                                        };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_gateway_send_message(first.gateway, &message));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_start(first.local));
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(first.gateway, "web"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_register_cb(first.local, outbound, &first));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(first.gateway, &message));
    TEST_ASSERT_EQUAL(0, atomic_load(&second.calls));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_register_cb(second.local, outbound, &second));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_start(second.local));
    second.fail = true;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_gateway_send_message(second.gateway, &message));
    TEST_ASSERT_EQUAL(1, atomic_load(&second.calls));
    const claw_im_gateway_media_t media = {.channel = "web", .chat_id = "chat", .path = "/system/file"};
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, claw_im_gateway_send_image(first.gateway, &media));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, claw_im_gateway_send_file(first.gateway, &media));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_register_cb(first.local, NULL, NULL));
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(first.gateway, "web"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_register_cb(first.local, outbound, &first));
    atomic_store(&first.entered, 0);
    atomic_store(&first.blocked, true);
    sender_t web = {.fixture = &first, .message = message}, local = web;
    local.message.channel = "local";
    im_test_task_t one, two;
    im_test_task_start(&one, send, &web);
    im_test_task_start(&two, send, &local);
    while (atomic_load(&first.entered) != 2) {
        im_test_sleep_ms(1);
    }
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_local_register_cb(first.local, outbound, &second));
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_im_local_stop(first.local, 1));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_local_delete(first.local));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_local_start(first.local));
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(first.gateway, "web"));
    TEST_ASSERT_FALSE(claw_im_gateway_channel_is_available(first.gateway, "local"));
    atomic_store(&first.blocked, false);
    im_test_task_join(&one);
    im_test_task_join(&two);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_stop(first.local, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_start(first.local));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_send_message(first.gateway, &message));
    // A duplicate provider must not disturb the existing owner's registrations.
    claw_im_local_handle_t duplicate = NULL;
    const claw_im_local_config_t same = {.gateway = first.gateway};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_local_create(&same, &duplicate));
    TEST_ASSERT_NULL(duplicate);
    TEST_ASSERT_TRUE(claw_im_gateway_channel_is_available(first.gateway, "web"));
    // A partial registration caused by capacity exhaustion is rolled back completely.
    claw_im_gateway_handle_t small;
    claw_im_gateway_config_t small_config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    small_config.max_platforms = 1;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&small_config, &small));
    const claw_im_local_config_t narrow = {.gateway = small};
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_local_create(&narrow, &duplicate));
    TEST_ASSERT_NULL(duplicate);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(small, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(small));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_local_stop(first.local, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(first.gateway, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_local_start(first.local));
    destroy(&first);
    destroy(&second);
    free(text);
    free(link);
    free(label);
}
