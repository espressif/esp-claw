/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Complete HTTPS download, optional streaming WeChat decryption, then atomic DATA file commit.
#pragma once
#include "claw_im_gateway.h"
typedef struct {
    const char *url, *fallback_url, *path;
    const char *aes_key_base64; // Optional; absent/empty means unencrypted wire data.
    size_t max_plaintext_bytes; // 0 => 2 MiB; at most 16 MiB, wire may include one padding block.
    const claw_im_gateway_control_t *control;
} claw_im_wechat_download_config_t;
// At most one fallback GET on transport failure, under the same 30-second cooperative deadline.
// Allocation, file-write, limit, cancellation and padding failures are not retried.
// On failure the old destination remains and *size_bytes is zero. Empty wire responses are invalid.
esp_err_t claw_im_wechat_download_file(const claw_im_wechat_download_config_t *config, size_t *size_bytes);
