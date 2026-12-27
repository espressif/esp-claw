/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_im_limits.h"
#include "claw_im_feishu.h"
#include "feishu_api.h"
#include "feishu_frame.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#define FEISHU_APP_ID_BYTES CLAW_IM_FEISHU_APP_ID_BYTES
#define FEISHU_SECRET_BYTES CLAW_IM_FEISHU_SECRET_BYTES
#define FEISHU_QUEUE_SIZE 8
#define FEISHU_DEDUP_ITEMS 64
#define FEISHU_MAX_ATTACHMENTS 16
struct claw_im_feishu_t {
    claw_im_gateway_handle_t gateway;
    claw_im_feishu_api_handle_t api;
    SemaphoreHandle_t mutex;
    QueueHandle_t frames;
    atomic_bool stop, started, connection_live, inbound_live;
    bool drained, enable_attachments;
    char app_id[FEISHU_APP_ID_BYTES], secret[FEISHU_SECRET_BYTES], root[CLAW_IM_PATH_BYTES];
    size_t max_file_bytes;
    uint64_t seen[FEISHU_DEDUP_ITEMS]; // Inbound worker only; reset when credentials change after stop.
    size_t seen_next;
};
typedef struct {
    const char *kind, *key, *name; // Borrowed from the content JSON tree.
} feishu_attachment_t;
typedef struct {
    char *text; // malloc-owned; only populated on successful parse.
    feishu_attachment_t attachments[FEISHU_MAX_ATTACHMENTS];
    size_t attachment_count;
} feishu_post_t;
esp_err_t feishu_post_parse(cJSON *content, feishu_post_t *out);
void feishu_connection_task(void *ctx);
void feishu_inbound_task(void *ctx);
void feishu_discard_frames(claw_im_feishu_handle_t h);
