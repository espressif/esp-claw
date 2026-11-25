/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Local/Web backend; outbound callbacks borrow the complete Gateway message until return.
#pragma once
#include "claw_im_gateway.h"
typedef struct claw_im_local_t *claw_im_local_handle_t;
typedef struct {
    claw_im_gateway_handle_t gateway; // Borrowed until delete; exclusively owns web/local registrations.
    bool log_messages;
} claw_im_local_config_t;
// Failed rollback retains a non-NULL output for host cleanup; never free a borrowed backend in use.
esp_err_t claw_im_local_create(const claw_im_local_config_t *config, claw_im_local_handle_t *out);
// Replacing a borrowed callback while it is executing returns INVALID_STATE; retry after quiescing callers.
esp_err_t claw_im_local_register_cb(claw_im_local_handle_t handle, claw_im_gateway_send_message_fn callback, void *ctx);
esp_err_t claw_im_local_start(claw_im_local_handle_t handle);
esp_err_t claw_im_local_stop(claw_im_local_handle_t handle, uint32_t timeout_ms);
// Requires a stopped/drained object and host API callers quiesced. A failed delete retains the handle.
esp_err_t claw_im_local_delete(claw_im_local_handle_t handle);
