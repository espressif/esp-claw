/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Private QQ ownership: lifecycle/config, synchronized token cache, and worker-only ingress state.
#pragma once
#include "claw_im_limits.h"
#include "claw_im_qq.h"
#include "claw_im_attachment.h"
#include "im_http.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#define QQ_APP_ID_BYTES CLAW_IM_QQ_APP_ID_BYTES
#define QQ_SECRET_BYTES CLAW_IM_QQ_SECRET_BYTES
#define QQ_TOKEN_BYTES 512
#define QQ_QUEUE_SIZE 8
#define QQ_FRAME_BYTES (64 * 1024)
#define QQ_TEXT_BYTES 1500
#define QQ_SEND_MS 120000
#define QQ_RETRY_MS 5000
#define QQ_DEDUP_ITEMS 64
#define QQ_API_BASE "https://api.sgroup.qq.com"
#define QQ_TOKEN_URL "https://bots.qq.com/app/getAppAccessToken"
struct claw_im_qq_t {
    claw_im_gateway_handle_t gateway;
    SemaphoreHandle_t mutex, auth_mutex;
    QueueHandle_t frames;
    atomic_bool stop, started, connection_live, inbound_live, refresh_token;
    bool drained, enable_attachments;
    char app_id[QQ_APP_ID_BYTES], secret[QQ_SECRET_BYTES], root[CLAW_IM_PATH_BYTES];
    char token[QQ_TOKEN_BYTES]; // auth_mutex protects token and expiration while workers run.
    int64_t token_expires;
    int message_type;
    size_t max_file_bytes;
    uint64_t seen[QQ_DEDUP_ITEMS]; // Inbound worker only; reset credentials while stopped.
    size_t seen_next;
};
typedef struct {
    claw_im_qq_handle_t owner;
    const claw_im_gateway_control_t *parent;
    claw_im_gateway_control_t control;
} qq_control_t;
void qq_control_init(qq_control_t *out, claw_im_qq_handle_t owner, const claw_im_gateway_control_t *parent,
                     uint32_t timeout_ms);
esp_err_t qq_get_auth(claw_im_qq_handle_t h, const claw_im_gateway_control_t *control, char **out);
esp_err_t qq_request(claw_im_qq_handle_t h, const char *url, const cJSON *body,
                     const claw_im_gateway_control_t *control, cJSON **out);
esp_err_t qq_send_message(const claw_im_gateway_message_t *message, void *ctx);
esp_err_t qq_send_image(const claw_im_gateway_media_t *media, void *ctx);
esp_err_t qq_send_file(const claw_im_gateway_media_t *media, void *ctx);
void qq_connection_task(void *ctx);
void qq_inbound_task(void *ctx);
void qq_discard_frames(claw_im_qq_handle_t h);
