/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t system_ui_launcher_decode_jpeg_icon(const uint8_t *jpeg_data,
                                              size_t jpeg_data_size,
                                              uint16_t target_side,
                                              uint8_t **out_pixels,
                                              size_t *out_pixels_size);

#ifdef __cplusplus
}
#endif
