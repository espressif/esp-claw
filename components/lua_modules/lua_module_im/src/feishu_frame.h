/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Feishu wire codec. No transport, Lua VM, global state, or capability dispatch.
#pragma once
#include "esp_err.h"
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define CLAW_IM_FEISHU_FRAME_BYTES (64 * 1024)
#define CLAW_IM_FEISHU_FRAME_HEADERS 16
#define CLAW_IM_FEISHU_HEADER_KEY_BYTES 32
#define CLAW_IM_FEISHU_HEADER_VALUE_BYTES 256
typedef struct claw_im_feishu_frame_t *claw_im_feishu_frame_handle_t;
typedef struct {
    const uint8_t *data;
    size_t length;
} claw_im_feishu_frame_config_t;
typedef struct {
    uint64_t sequence, log_id;
    int32_t service, method;
    const uint8_t *payload; // Borrowed until frame_delete; binary, not NUL-terminated.
    size_t payload_length;
} claw_im_feishu_frame_info_t;
// Copies and validates the complete protobuf message. On failure *out is NULL.
esp_err_t claw_im_feishu_frame_create(const claw_im_feishu_frame_config_t *config, claw_im_feishu_frame_handle_t *out);
esp_err_t claw_im_feishu_frame_delete(claw_im_feishu_frame_handle_t handle);
esp_err_t claw_im_feishu_frame_get_info(claw_im_feishu_frame_handle_t handle, claw_im_feishu_frame_info_t *out);
// Never truncates. NOT_FOUND is distinct from an empty header value.
esp_err_t claw_im_feishu_frame_get_header(claw_im_feishu_frame_handle_t handle, const char *key, char *out,
                                          size_t size);
// Caller frees *out. Preserves every non-payload field, including unknown fields.
esp_err_t claw_im_feishu_frame_encode_response(claw_im_feishu_frame_handle_t handle, const uint8_t *payload,
                                               size_t length, uint8_t **out, size_t *out_length);
esp_err_t claw_im_feishu_frame_encode_ping(int32_t service, uint8_t **out, size_t *out_length);
#ifdef __cplusplus
}
#endif
