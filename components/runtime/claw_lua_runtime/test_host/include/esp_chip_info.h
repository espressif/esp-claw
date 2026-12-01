/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdint.h>
#define CONFIG_IDF_TARGET "host"
#define CHIP_FEATURE_EMB_FLASH (1u << 0)
#define CHIP_FEATURE_WIFI_BGN (1u << 1)
#define CHIP_FEATURE_BLE (1u << 4)
#define CHIP_FEATURE_BT (1u << 5)
#define CHIP_FEATURE_IEEE802154 (1u << 6)
#define CHIP_FEATURE_EMB_PSRAM (1u << 7)
typedef struct {
    uint32_t features;
    unsigned revision, cores;
} esp_chip_info_t;
static inline void esp_chip_info(esp_chip_info_t *info)
{
    *info = (esp_chip_info_t) {
        .features = CHIP_FEATURE_WIFI_BGN | CHIP_FEATURE_BLE, .revision = 1, .cores = 2
    };
}
