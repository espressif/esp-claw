/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// WeChat wire-compatible AES-128-ECB + PKCS#7. The sink must discard partial output on any error.
// Single caller; the write callback must not reenter this object. This preserves the existing wire protocol.
#pragma once
#include "claw_im_gateway.h"
#define CLAW_IM_WECHAT_AES_BYTES 16
#define CLAW_IM_WECHAT_CRYPTO_MAX_BYTES (16 * 1024 * 1024)
typedef struct claw_im_wechat_cipher_t *claw_im_wechat_cipher_handle_t;
typedef esp_err_t (*claw_im_wechat_cipher_write_fn)(const unsigned char *bytes, size_t length, void *ctx);
typedef struct {
    const unsigned char *key; // Exactly 16 bytes, imported as a volatile PSA AES key.
    bool encrypt;
    size_t max_plaintext_bytes;               // 0 defaults to 16 MiB. Ciphertext may include one extra padding block.
    const claw_im_gateway_control_t *control; // Borrowed through delete.
    claw_im_wechat_cipher_write_fn write;
    void *write_ctx;
} claw_im_wechat_cipher_config_t;
esp_err_t claw_im_wechat_cipher_create(const claw_im_wechat_cipher_config_t *config,
                                       claw_im_wechat_cipher_handle_t *out);
esp_err_t claw_im_wechat_cipher_update(claw_im_wechat_cipher_handle_t handle, const unsigned char *bytes,
                                       size_t length);
// A single successful finish is required. All subsequent updates/finishes fail.
esp_err_t claw_im_wechat_cipher_finish(claw_im_wechat_cipher_handle_t handle);
esp_err_t claw_im_wechat_cipher_delete(claw_im_wechat_cipher_handle_t handle);
// Strict length-delimited hex, or Base64(raw16)/Base64(hex32); no NUL-termination assumption on decoded bytes.
esp_err_t claw_im_wechat_key_decode_hex(const char *hex, size_t length, unsigned char out[CLAW_IM_WECHAT_AES_BYTES]);
esp_err_t claw_im_wechat_key_decode(const char *encoded, unsigned char out[CLAW_IM_WECHAT_AES_BYTES]);
