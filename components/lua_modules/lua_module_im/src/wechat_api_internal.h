/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_im_limits.h"
#include "wechat_api.h"
#include "wechat_http.h"
#define WECHAT_TOKEN_BYTES CLAW_IM_WECHAT_TOKEN_BYTES
#define WECHAT_BASE_BYTES CLAW_IM_WECHAT_URL_BYTES
#define WECHAT_APP_BYTES 64
#define WECHAT_VERSION_BYTES 32
#define WECHAT_ROUTE_BYTES 64
#define WECHAT_SEND_MS 120000
#define WECHAT_API_MS 15000
#define WECHAT_TEXT_CHUNK_BYTES 4000
struct claw_im_wechat_api_t {
    char token[WECHAT_TOKEN_BYTES], base[WECHAT_BASE_BYTES], cdn[WECHAT_BASE_BYTES];
    char app[WECHAT_APP_BYTES], version[WECHAT_VERSION_BYTES], route[WECHAT_ROUTE_BYTES];
    bool (*stop_requested)(void *ctx);
    void *stop_ctx;
};
typedef struct {
    claw_im_wechat_api_handle_t owner;
    const claw_im_gateway_control_t *parent;
    claw_im_gateway_control_t control;
} wechat_api_control_t;
void wechat_api_control_init(wechat_api_control_t *out, claw_im_wechat_api_handle_t h,
                             const claw_im_gateway_control_t *parent, uint32_t timeout_ms);
bool wechat_api_text_valid(const char *text, size_t maximum, bool empty);
// Bounded response parsing; recover numeric message_id tokens as exact decimal strings.
esp_err_t wechat_api_parse_json(const char *text, size_t length, cJSON **out);
esp_err_t wechat_api_post(claw_im_wechat_api_handle_t h, const char *endpoint, cJSON *body, uint32_t timeout_ms, bool long_poll,
                          const claw_im_gateway_control_t *control, cJSON **out);
esp_err_t wechat_api_add_base(cJSON *body);
// Caller owns the root and the returned item is a borrowed child; no unattached JSON nodes on failure.
esp_err_t wechat_api_message(const char *chat, const char *context, cJSON **root, cJSON **item);
esp_err_t wechat_api_submit(claw_im_wechat_api_handle_t h, cJSON *body, const claw_im_gateway_control_t *control);
char *wechat_api_urlencode(const char *text);
