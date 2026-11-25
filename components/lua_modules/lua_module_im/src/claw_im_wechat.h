/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Host-owned WeChat messaging backend. QR login has its own independent owner.
#pragma once
#include "claw_im_gateway.h"
typedef struct claw_im_wechat_t *claw_im_wechat_handle_t;
typedef struct {
    const char *token, *base_url, *cdn_base_url, *app_id, *client_version, *route_tag;
} claw_im_wechat_client_config_t;
typedef struct {
    claw_im_gateway_handle_t gateway;             // Borrowed until delete succeeds.
    const claw_im_wechat_client_config_t *client; // Copied; NULL selects unconfigured defaults.
    const char *storage_root_dir;
    size_t max_inbound_file_bytes;
    bool enable_inbound_attachments;
} claw_im_wechat_config_t;
esp_err_t claw_im_wechat_create(const claw_im_wechat_config_t *config, claw_im_wechat_handle_t *out);
// Only after successful drain. A changed client clears cursor, deduplication and chat context.
esp_err_t claw_im_wechat_set_client(claw_im_wechat_handle_t h, const claw_im_wechat_client_config_t *config);
esp_err_t claw_im_wechat_start(claw_im_wechat_handle_t h);
esp_err_t claw_im_wechat_stop(claw_im_wechat_handle_t h, uint32_t timeout_ms);
// Failed stop/delete retains the owner. Quiesce external API callers before delete.
esp_err_t claw_im_wechat_delete(claw_im_wechat_handle_t h);
