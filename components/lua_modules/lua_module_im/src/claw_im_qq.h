/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native QQ backend; lifecycle/configuration is host-owned, outbound traffic uses IM Gateway.
#pragma once
#include "claw_im_gateway.h"
typedef struct claw_im_qq_t *claw_im_qq_handle_t;
typedef struct {
    claw_im_gateway_handle_t gateway;
    const char *app_id;
    const char *app_secret;
    const char *storage_root_dir;
    size_t max_inbound_file_bytes;
    bool enable_inbound_attachments;
    int message_type; // 0 = text, 2 = markdown.
} claw_im_qq_config_t;
esp_err_t claw_im_qq_create(const claw_im_qq_config_t *config, claw_im_qq_handle_t *out);
// Credentials are copied and can change only after successful stop/drain.
esp_err_t claw_im_qq_set_credentials(claw_im_qq_handle_t h, const char *app_id, const char *secret, int message_type);
esp_err_t claw_im_qq_start(claw_im_qq_handle_t h);
esp_err_t claw_im_qq_stop(claw_im_qq_handle_t h, uint32_t timeout_ms);
// Failed stop/delete retains the object; quiesce host API callers before delete.
esp_err_t claw_im_qq_delete(claw_im_qq_handle_t h);
