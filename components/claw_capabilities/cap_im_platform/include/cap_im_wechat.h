/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "claw_im_gateway.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *token;
    const char *base_url;
    const char *cdn_base_url;
    const char *account_id;
    const char *app_id;
    const char *client_version;
    const char *route_tag;
} cap_im_wechat_client_config_t;

typedef struct {
    const char *storage_root_dir;
    size_t max_inbound_file_bytes;
    bool enable_inbound_attachments;
} cap_im_wechat_attachment_config_t;

esp_err_t cap_im_wechat_register_group(claw_im_gateway_handle_t gateway);
esp_err_t cap_im_wechat_set_client_config(const cap_im_wechat_client_config_t *config);
esp_err_t cap_im_wechat_set_attachment_config(
    const cap_im_wechat_attachment_config_t *config);
esp_err_t cap_im_wechat_start(void);
esp_err_t cap_im_wechat_stop(void);

#ifdef __cplusplus
}
#endif
