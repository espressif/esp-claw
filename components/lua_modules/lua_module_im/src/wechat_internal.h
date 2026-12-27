/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_im_wechat.h"
#include "wechat_api_internal.h"
#include "claw_im_attachment.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#define WECHAT_QUEUE_ITEMS 8
#define WECHAT_POLL_ITEMS 32
#define WECHAT_DEDUP_ITEMS 64
#define WECHAT_CHAT_ITEMS 32
#define WECHAT_CONTEXT_TOTAL_BYTES (16 * 1024)
#define WECHAT_MAX_ATTACHMENTS 16
#define WECHAT_STAGE_LIMIT 5
#define WECHAT_IDLE_MS 50
#define WECHAT_RETRY_MS 2000
#define WECHAT_LOCK_MS 1000
#define WECHAT_ENQUEUE_MS 1000
struct wechat_chat_t {
    char id[CLAW_IM_CHAT_BYTES];
    char *context;
    unsigned stage_count;
};
struct claw_im_wechat_t {
    claw_im_gateway_handle_t gateway;
    claw_im_wechat_api_handle_t api;
    SemaphoreHandle_t lifecycle, chats_mutex;
    QueueHandle_t messages;
    atomic_bool stop, started, poll_live, inbound_live;
    bool drained, enable_attachments;
    char root[CLAW_IM_PATH_BYTES];
    size_t max_file_bytes;
    char *cursor; // Poll worker only; reset after drain when the client changes.
    uint32_t poll_ms;
    struct wechat_chat_t chats[WECHAT_CHAT_ITEMS]; // chats_mutex, including outbound snapshots.
    size_t chat_next, context_bytes;
    uint64_t seen[WECHAT_DEDUP_ITEMS]; // Inbound worker only; no replay after partial effects.
    size_t seen_next;
};
typedef struct {
    const char *url, *param, *name, *kind, *mime;
    char key[45]; // Canonical Base64; empty means plaintext.
    unsigned ordinal;
} wechat_attachment_t;
typedef struct {
    cJSON *root;
    const char *chat, *sender, *context;
    char id[CLAW_IM_CHAT_BYTES];
    char *text;
    size_t attachment_count;
    wechat_attachment_t attachments[WECHAT_MAX_ATTACHMENTS];
} wechat_message_t;
bool wechat_stopped(void *ctx);
void wechat_poll_task(void *ctx);
void wechat_inbound_task(void *ctx);
void wechat_discard_messages(claw_im_wechat_handle_t h);
void wechat_clear_chats(claw_im_wechat_handle_t h); // Drained host only.
esp_err_t wechat_remember_context(claw_im_wechat_handle_t h, const char *chat, const char *token);
esp_err_t wechat_send_message(const claw_im_gateway_message_t *message, void *ctx);
esp_err_t wechat_send_image(const claw_im_gateway_media_t *message, void *ctx);
// Parse consumes root on every path. All known fields/attachments are checked before effects.
// Optional error_field receives a static field path on validation failure.
esp_err_t wechat_message_parse(cJSON *root, wechat_message_t **out, const char **error_field);
void wechat_message_delete(wechat_message_t *message);
esp_err_t wechat_member(const cJSON *root, const char *name, const cJSON **out);
esp_err_t wechat_string(const cJSON *root, const char *name, size_t max, bool required, const char **out);
