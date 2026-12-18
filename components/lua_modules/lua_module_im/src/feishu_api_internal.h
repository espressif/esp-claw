/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_im_limits.h"
#include "feishu_api.h"
#include "im_http.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#define FEISHU_API_BASE "https://open.feishu.cn/open-apis"
#define FEISHU_ENDPOINT_URL "https://open.feishu.cn/callback/ws/endpoint"
#define FEISHU_APP_ID_BYTES CLAW_IM_FEISHU_APP_ID_BYTES
#define FEISHU_APP_SECRET_BYTES CLAW_IM_FEISHU_SECRET_BYTES
#define FEISHU_TOKEN_BYTES 512
#define FEISHU_RESOURCE_KEY_BYTES 256
#define FEISHU_TOKEN_MAX_SECONDS (7 * 24 * 60 * 60)
#define FEISHU_TOKEN_INVALID 99991663
#define FEISHU_CARD_MARKDOWN_BYTES 6000
#define FEISHU_CARD_CONTENT_BYTES 8192
#define FEISHU_API_SEND_MS 120000
#define FEISHU_API_CHUNK_BYTES 1800
struct claw_im_feishu_api_t {
    char app_id[FEISHU_APP_ID_BYTES], secret[FEISHU_APP_SECRET_BYTES], token[FEISHU_TOKEN_BYTES];
    int64_t expires;
    SemaphoreHandle_t auth_mutex;
    atomic_bool refresh;
    bool (*stop_requested)(void *ctx);
    void *stop_ctx;
};
typedef struct {
    claw_im_feishu_api_handle_t owner;
    const claw_im_gateway_control_t *parent;
    claw_im_gateway_control_t control;
} feishu_api_control_t;
void feishu_api_control_init(feishu_api_control_t *out, claw_im_feishu_api_handle_t h,
                             const claw_im_gateway_control_t *parent, uint32_t timeout_ms);
esp_err_t feishu_api_get_auth(claw_im_feishu_api_handle_t h, const claw_im_gateway_control_t *control, char **out);
esp_err_t feishu_api_authorized(claw_im_feishu_api_handle_t h, const char *url,
                                const claw_im_gateway_control_t *control, im_http_handle_t *out);
esp_err_t feishu_api_check_result(claw_im_feishu_api_handle_t h, im_http_handle_t http, cJSON *root);
esp_err_t feishu_api_send_content(claw_im_feishu_api_handle_t h, const char *chat, const char *type,
                                  const cJSON *content, const claw_im_gateway_control_t *control);
