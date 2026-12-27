/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ESP_VIDEO_DEVICE_SOURCE_UNKNOWN = 0,
    ESP_VIDEO_DEVICE_SOURCE_MIPI_CSI,
    ESP_VIDEO_DEVICE_SOURCE_DVP,
    ESP_VIDEO_DEVICE_SOURCE_SPI,
    ESP_VIDEO_DEVICE_SOURCE_USB_UVC,
} esp_video_device_source_t;

typedef struct {
    char path[16];
    esp_video_device_source_t source;
    uint32_t capabilities;
    bool removable;
} esp_video_capture_device_info_t;

esp_err_t esp_video_get_capture_device_count(size_t *count);
esp_err_t esp_video_get_capture_device_info(size_t index, esp_video_capture_device_info_t *info);

#ifdef __cplusplus
}
#endif
