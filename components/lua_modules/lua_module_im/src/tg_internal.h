/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Private Telegram state: lifecycle owns config; only the poll worker changes the update offset.
#pragma once
#include "claw_im_limits.h"
#include "claw_im_tg.h"
#include "claw_im_attachment.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#define TG_TOKEN_BYTES CLAW_IM_TELEGRAM_TOKEN_BYTES
#define TG_TEXT_CHUNK_BYTES 4096
#define TG_ATTACHMENT_QUEUE 8
#define TG_POLL_SECONDS 1
#define TG_SOCKET_MS 2000
#define TG_REQUEST_MS 30000
#define TG_SEND_MS 120000
#define TG_API_BASE "https://api.telegram.org"
struct claw_im_tg_t {
    claw_im_gateway_handle_t gateway;
    SemaphoreHandle_t mutex;
    QueueHandle_t attachments;
    atomic_bool stop, started, poll_live, attachment_live;
    bool drained, enable_attachments;
    char token[TG_TOKEN_BYTES];
    char root[CLAW_IM_PATH_BYTES];
    size_t max_file_bytes;
    int64_t next_update_id;
};
typedef struct {
    claw_im_tg_handle_t owner;
    const claw_im_gateway_control_t *parent;
    claw_im_gateway_control_t control;
} tg_control_t;
void tg_control_init(tg_control_t *control, claw_im_tg_handle_t owner, const claw_im_gateway_control_t *parent,
                     uint32_t timeout_ms);
// Request tree borrowed; response tree owned by caller. HTTP success also requires Telegram ok:true.
esp_err_t tg_request(claw_im_tg_handle_t h, const char *method, const cJSON *body,
                     const claw_im_gateway_control_t *control, cJSON **response);
esp_err_t tg_send_message(const claw_im_gateway_message_t *message, void *ctx);
esp_err_t tg_send_image(const claw_im_gateway_media_t *media, void *ctx);
esp_err_t tg_send_file(const claw_im_gateway_media_t *media, void *ctx);
void tg_poll_task(void *ctx);
void tg_attachment_task(void *ctx);
void tg_discard_attachments(claw_im_tg_handle_t h);
