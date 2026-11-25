/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// A single WeChat upload owns one open file, generated keys and a fixed-size cipher/HTTP pipeline.
#pragma once
#include "claw_im_gateway.h"
typedef struct claw_im_wechat_upload_t *claw_im_wechat_upload_handle_t;
typedef struct {
    const char *path;
    size_t max_file_bytes;                    // 0 => 16 MiB.
    const claw_im_gateway_control_t *control; // Callbacks/context borrowed until delete.
} claw_im_wechat_upload_config_t;
typedef struct {
    size_t plaintext_bytes, ciphertext_bytes;
    char md5_hex[33], aes_key_hex[33], aes_key_base64[45], filekey_hex[33];
} claw_im_wechat_upload_info_t;
// Computes the protocol MD5 incrementally and retains the open descriptor; at most 120 seconds per object.
esp_err_t claw_im_wechat_upload_create(const claw_im_wechat_upload_config_t *config,
                                       claw_im_wechat_upload_handle_t *out);
// Borrowed until delete, intended for getuploadurl negotiation. Treat key fields as secrets.
const claw_im_wechat_upload_info_t *claw_im_wechat_upload_get_info(claw_im_wechat_upload_handle_t handle);
// One attempt. Rehashes while encrypting, refuses a changed file before completing the body, then validates
// the complete HTTP response. On success caller owns *encrypted_param and releases it with free().
esp_err_t claw_im_wechat_upload_send(claw_im_wechat_upload_handle_t handle, const char *url, char **encrypted_param);
esp_err_t claw_im_wechat_upload_delete(claw_im_wechat_upload_handle_t handle);
