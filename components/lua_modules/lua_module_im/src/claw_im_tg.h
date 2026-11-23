/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native Telegram backend. All outbound calls go through the borrowed IM Gateway.
#pragma once
#include "claw_im_gateway.h"
typedef struct claw_im_tg_t *claw_im_tg_handle_t;
typedef struct {
    claw_im_gateway_handle_t gateway;
    const char *bot_token;         // Copied; empty means configured but inactive.
    const char *storage_root_dir;  // Copied DATA attachment root.
    size_t max_inbound_file_bytes; // Required with inbound attachments; maximum 16 MiB.
    bool enable_inbound_attachments;
} claw_im_tg_config_t;
esp_err_t claw_im_tg_create(const claw_im_tg_config_t *config, claw_im_tg_handle_t *out);
// Requires stopped/drained. Changing the token resets the in-memory update offset.
esp_err_t claw_im_tg_set_token(claw_im_tg_handle_t handle, const char *token);
esp_err_t claw_im_tg_start(claw_im_tg_handle_t handle);
esp_err_t claw_im_tg_stop(claw_im_tg_handle_t handle, uint32_t timeout_ms);
// Stop and quiesce host API callers first; a failed delete retains the handle.
esp_err_t claw_im_tg_delete(claw_im_tg_handle_t handle);
