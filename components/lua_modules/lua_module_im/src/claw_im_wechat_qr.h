/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Independent QR login owner. Credentials are returned for explicit host/user persistence, never auto-saved.
#pragma once
#include "claw_im_gateway.h"
typedef struct claw_im_wechat_qr_t *claw_im_wechat_qr_handle_t;
typedef struct {
    const char *base_url, *app_id, *client_version, *route_tag; // Copied; NULL fields select protocol defaults.
} claw_im_wechat_qr_config_t;
typedef struct {
    bool active, completed;
    char session_key[64], status[32], message[160], qr_data_url[256];
    char account_id[64], user_id[96], token[256], base_url[160];
} claw_im_wechat_qr_status_t;
esp_err_t claw_im_wechat_qr_create(const claw_im_wechat_qr_config_t *config, claw_im_wechat_qr_handle_t *out);
// Asynchronous. force replaces the generation; replies for the previous generation cannot publish state.
esp_err_t claw_im_wechat_qr_start_login(claw_im_wechat_qr_handle_t handle, const char *account_id, bool force);
esp_err_t claw_im_wechat_qr_cancel_login(claw_im_wechat_qr_handle_t handle);
esp_err_t claw_im_wechat_qr_get_status(claw_im_wechat_qr_handle_t handle, claw_im_wechat_qr_status_t *out);
// Terminal stop. Timeout retains the owner and worker for retry; deletion requires successful drain.
// The host must quiesce external callers before deleting the borrowed handle.
esp_err_t claw_im_wechat_qr_stop(claw_im_wechat_qr_handle_t handle, uint32_t timeout_ms);
esp_err_t claw_im_wechat_qr_delete(claw_im_wechat_qr_handle_t handle);
