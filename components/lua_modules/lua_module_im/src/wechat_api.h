/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native WeChat message protocol. Immutable credentials; the host quiesces calls before deletion.
#pragma once
#include "claw_im_gateway.h"
#include "cJSON.h"
#define CLAW_IM_WECHAT_DEFAULT_BASE "https://ilinkai.weixin.qq.com"
#define CLAW_IM_WECHAT_DEFAULT_CDN "https://novac2c.cdn.weixin.qq.com/c2c"
#define CLAW_IM_WECHAT_DEFAULT_APP "bot"
#define CLAW_IM_WECHAT_DEFAULT_VERSION "131329"
#define CLAW_IM_WECHAT_CONTEXT_BYTES 2048
#define CLAW_IM_WECHAT_CURSOR_BYTES 4096
#define CLAW_IM_WECHAT_POLL_MS 35000
typedef struct claw_im_wechat_api_t *claw_im_wechat_api_handle_t;
typedef struct {
    const char *token, *base_url, *cdn_base_url, *app_id, *client_version, *route_tag; // Copied.
    bool (*stop_requested)(void *ctx);
    void *stop_ctx; // Borrowed until delete.
} claw_im_wechat_api_config_t;
esp_err_t claw_im_wechat_api_create(const claw_im_wechat_api_config_t *config, claw_im_wechat_api_handle_t *out);
esp_err_t claw_im_wechat_api_delete(claw_im_wechat_api_handle_t handle);
// Caller owns the bounded, complete JSON object. Advancing the cursor is the poll owner's responsibility.
esp_err_t claw_im_wechat_api_poll(claw_im_wechat_api_handle_t handle, const char *cursor, uint32_t poll_ms,
                                  const claw_im_gateway_control_t *control, cJSON **out);
// context_token is an optional borrowed snapshot of the latest inbound chat context.
esp_err_t claw_im_wechat_api_send_text(claw_im_wechat_api_handle_t handle, const claw_im_gateway_message_t *message,
                                       const char *context_token);
esp_err_t claw_im_wechat_api_send_image(claw_im_wechat_api_handle_t handle, const claw_im_gateway_media_t *media,
                                        const char *context_token);

// QR requests send only the client headers, never the configured bot token.
esp_err_t claw_im_wechat_api_get_qrcode(claw_im_wechat_api_handle_t handle, const claw_im_gateway_control_t *control,
                                        cJSON **out);
esp_err_t claw_im_wechat_api_get_qr_status(claw_im_wechat_api_handle_t handle, const char *base_url, const char *qrcode,
                                           const claw_im_gateway_control_t *control, cJSON **out);
