/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native Feishu HTTP protocol. The host owns lifecycle and quiesces calls before deletion.
#pragma once
#include "claw_im_attachment.h"
#include "cJSON.h"
typedef struct claw_im_feishu_api_t *claw_im_feishu_api_handle_t;
typedef struct {
    const char *app_id, *app_secret; // Copied, immutable for this instance.
    bool (*stop_requested)(void *ctx);
    void *stop_ctx; // Borrowed until delete.
} claw_im_feishu_api_config_t;
typedef struct {
    const char *message_id, *resource_key, *kind, *path;
    size_t max_bytes;
    const claw_im_gateway_control_t *control;
} claw_im_feishu_resource_config_t;
esp_err_t claw_im_feishu_api_create(const claw_im_feishu_api_config_t *config, claw_im_feishu_api_handle_t *out);
esp_err_t claw_im_feishu_api_delete(claw_im_feishu_api_handle_t handle);
// Caller owns the complete bounded response object; no generic arbitrary-URL API.
esp_err_t claw_im_feishu_api_get_endpoint(claw_im_feishu_api_handle_t handle, const claw_im_gateway_control_t *control,
                                          cJSON **out);
// Cards are selected locally when they fit. An attempted send is never retried as text.
esp_err_t claw_im_feishu_api_send_message(claw_im_feishu_api_handle_t handle, const claw_im_gateway_message_t *message);
esp_err_t claw_im_feishu_api_send_text(claw_im_feishu_api_handle_t handle, const claw_im_gateway_message_t *message);
esp_err_t claw_im_feishu_api_send_image(claw_im_feishu_api_handle_t handle, const claw_im_gateway_media_t *media);
esp_err_t claw_im_feishu_api_send_file(claw_im_feishu_api_handle_t handle, const claw_im_gateway_media_t *media);
esp_err_t claw_im_feishu_api_download(claw_im_feishu_api_handle_t handle,
                                      const claw_im_feishu_resource_config_t *config,
                                      claw_im_attachment_download_result_t *out);
