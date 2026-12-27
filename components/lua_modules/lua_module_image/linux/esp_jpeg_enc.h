/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "esp_jpeg_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DEFAULT_JPEG_ENC_CONFIG() {.src_type = JPEG_PIXEL_FORMAT_YCbYCr, .subsampling = JPEG_SUBSAMPLE_420}

typedef void *jpeg_enc_handle_t;

typedef struct {
    int width;
    int height;
    jpeg_pixel_format_t src_type;
    jpeg_subsampling_t subsampling;
    uint8_t quality;
} jpeg_enc_config_t;

jpeg_error_t jpeg_enc_open(jpeg_enc_config_t *info, jpeg_enc_handle_t *jpeg_enc);
jpeg_error_t jpeg_enc_process(const jpeg_enc_handle_t jpeg_enc, const uint8_t *in_buf, int inbuf_size, uint8_t *out_buf,
                              int outbuf_size, int *out_size);
jpeg_error_t jpeg_enc_close(jpeg_enc_handle_t jpeg_enc);

#ifdef __cplusplus
}
#endif
