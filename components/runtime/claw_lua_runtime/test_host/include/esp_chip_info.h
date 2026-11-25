/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#define CONFIG_IDF_TARGET "host"
typedef struct {
    unsigned revision, cores;
} esp_chip_info_t;
static inline void esp_chip_info(esp_chip_info_t *info)
{
    *info = (esp_chip_info_t) {
        .revision = 1, .cores = 2
    };
}
