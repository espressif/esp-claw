/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Concurrent native sends validate callback lifetime, stop budgets and no metadata truncation.
#include "claw_im_local.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    claw_im_gateway_handle_t gateway;
    claw_im_local_handle_t local;
    atomic_uint calls, entered;
    atomic_bool blocked;
    bool fail;
} fixture_t;
int64_t esp_timer_get_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static esp_err_t outbound(const claw_im_gateway_message_t *message, void *ctx)
{
    fixture_t *f = ctx;
    assert(!strcmp(message->chat_id, "chat") && !strcmp(message->message_id, "1234"));
    assert(!strcmp(message->event_type, "reply") && strlen(message->message) == 40000);
    assert(strlen(message->link_url) == 900 && strlen(message->link_label) == 120);
    assert(claw_im_local_stop(f->local, 0) == ESP_ERR_INVALID_STATE);
    assert(claw_im_gateway_channel_is_available(f->gateway, message->channel));
    assert(claw_im_local_delete(f->local) == ESP_ERR_INVALID_STATE);
    assert(claw_im_local_register_cb(f->local, NULL, NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_im_local_register_cb(f->local, outbound, f) == ESP_OK);
    atomic_fetch_add(&f->calls, 1); atomic_fetch_add(&f->entered, 1);
    while (atomic_load(&f->blocked)) {
        usleep(1000);
    }
    return f->fail ? ESP_FAIL : ESP_OK;
}

static void create(fixture_t *f)
{
    assert(claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &f->gateway) == ESP_OK);
    assert(claw_im_local_create(&(claw_im_local_config_t) {
        .gateway = f->gateway
    }, &f->local) == ESP_OK);
}

static void destroy(fixture_t *f)
{
    assert(claw_im_local_stop(f->local, 0) == ESP_OK);
    assert(claw_im_local_delete(f->local) == ESP_OK);
    assert(!claw_im_gateway_channel_is_available(f->gateway, "local"));
    assert(claw_im_gateway_stop(f->gateway, 0) == ESP_OK);
    assert(claw_im_gateway_delete(f->gateway) == ESP_OK);
}

typedef struct {
    fixture_t *fixture;
    claw_im_gateway_message_t message;
} sender_t;
static void *send(void *ctx)
{
    sender_t *s = ctx;
    assert(claw_im_gateway_send_message(s->fixture->gateway, &s->message) == ESP_OK);
    return NULL;
}

int main(void)
{
    fixture_t first = {0}, second = {0};
    create(&first); create(&second);
    char *text = malloc(40001), *link = malloc(901), *label = malloc(121);
    assert(text && link && label);
    memset(text, 'x', 40000); text[40000] = 0;
    memset(link, 'u', 900); link[900] = 0;
    memset(label, 'l', 120); label[120] = 0;
    claw_im_gateway_message_t message = {.channel = "web", .chat_id = "chat", .message_id = "1234",
                                         .event_type = "reply", .message = text, .link_url = link, .link_label = label
                                        };
    assert(claw_im_gateway_send_message(first.gateway, &message) == ESP_ERR_INVALID_STATE);
    assert(claw_im_local_start(first.local) == ESP_OK);
    assert(!claw_im_gateway_channel_is_available(first.gateway, "web"));
    assert(claw_im_local_register_cb(first.local, outbound, &first) == ESP_OK);
    assert(claw_im_gateway_send_message(first.gateway, &message) == ESP_OK);
    assert(!atomic_load(&second.calls));
    assert(claw_im_local_register_cb(second.local, outbound, &second) == ESP_OK);
    assert(claw_im_local_start(second.local) == ESP_OK);
    second.fail = true;
    assert(claw_im_gateway_send_message(second.gateway, &message) == ESP_FAIL);
    assert(atomic_load(&second.calls) == 1);
    const claw_im_gateway_media_t media = {.channel = "web", .chat_id = "chat", .path = "/system/file"};
    assert(claw_im_gateway_send_image(first.gateway, &media) == ESP_ERR_NOT_SUPPORTED);
    assert(claw_im_gateway_send_file(first.gateway, &media) == ESP_ERR_NOT_SUPPORTED);
    assert(claw_im_local_register_cb(first.local, NULL, NULL) == ESP_OK);
    assert(!claw_im_gateway_channel_is_available(first.gateway, "web"));
    assert(claw_im_local_register_cb(first.local, outbound, &first) == ESP_OK);
    atomic_store(&first.entered, 0); atomic_store(&first.blocked, true);
    sender_t web = {.fixture = &first, .message = message}, local = web;
    local.message.channel = "local";
    pthread_t one, two;
    assert(!pthread_create(&one, NULL, send, &web));
    assert(!pthread_create(&two, NULL, send, &local));
    while (atomic_load(&first.entered) != 2) {
        usleep(1000);
    }
    assert(claw_im_local_register_cb(first.local, outbound, &second) == ESP_ERR_INVALID_STATE);
    assert(claw_im_local_stop(first.local, 1) == ESP_ERR_TIMEOUT);
    assert(claw_im_local_delete(first.local) == ESP_ERR_INVALID_STATE);
    assert(claw_im_local_start(first.local) == ESP_ERR_INVALID_STATE);
    assert(!claw_im_gateway_channel_is_available(first.gateway, "web"));
    assert(!claw_im_gateway_channel_is_available(first.gateway, "local"));
    atomic_store(&first.blocked, false);
    assert(!pthread_join(one, NULL)); assert(!pthread_join(two, NULL));
    assert(claw_im_local_stop(first.local, 0) == ESP_OK);
    assert(claw_im_local_start(first.local) == ESP_OK);
    assert(claw_im_gateway_send_message(first.gateway, &message) == ESP_OK);
    // A duplicate provider must not disturb the existing owner's registrations.
    claw_im_local_handle_t duplicate = NULL;
    assert(claw_im_local_create(&(claw_im_local_config_t) {
        .gateway = first.gateway
    }, &duplicate) == ESP_ERR_INVALID_STATE);
    assert(!duplicate && claw_im_gateway_channel_is_available(first.gateway, "web"));
    // A partial registration caused by capacity exhaustion is rolled back completely.
    claw_im_gateway_handle_t small;
    claw_im_gateway_config_t small_config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    small_config.max_platforms = 1;
    assert(claw_im_gateway_create(&small_config, &small) == ESP_OK);
    assert(claw_im_local_create(&(claw_im_local_config_t) {
        .gateway = small
    }, &duplicate) == ESP_ERR_NO_MEM && !duplicate);
    assert(claw_im_gateway_stop(small, 0) == ESP_OK);
    assert(claw_im_gateway_delete(small) == ESP_OK);
    assert(claw_im_local_stop(first.local, 0) == ESP_OK);
    assert(claw_im_gateway_stop(first.gateway, 0) == ESP_OK);
    assert(claw_im_local_start(first.local) == ESP_ERR_INVALID_STATE);
    destroy(&first); destroy(&second);
    free(text); free(link); free(label);
    puts("PASS: native Local/Web ownership, callbacks, full metadata, concurrent drain and failure rollback");
}
