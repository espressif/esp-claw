/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The subset of espressif/esp_new_jpeg that firmware components use; values match the real library.
#define JPEG_FOURCC_TO_INT(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

typedef enum {
    JPEG_PIXEL_FORMAT_RGB888    = JPEG_FOURCC_TO_INT('R', 'G', 'B', '3'),
    JPEG_PIXEL_FORMAT_YCbYCr    = JPEG_FOURCC_TO_INT('Y', 'U', 'Y', 'V'),
    JPEG_PIXEL_FORMAT_RGB565_BE = JPEG_FOURCC_TO_INT('R', 'G', 'B', 'B'),
    JPEG_PIXEL_FORMAT_RGB565_LE = JPEG_FOURCC_TO_INT('R', 'G', 'B', 'L'),
    JPEG_PIXEL_FORMAT_CbYCrY    = JPEG_FOURCC_TO_INT('U', 'Y', 'V', 'Y'),
} jpeg_pixel_format_t;

typedef enum {
    JPEG_ERR_OK   = 0,
    JPEG_ERR_FAIL = -1,
} jpeg_error_t;

typedef enum {
    JPEG_SUBSAMPLE_422 = 2,
    JPEG_SUBSAMPLE_420 = 3,
} jpeg_subsampling_t;

#ifdef __cplusplus
}
#endif
