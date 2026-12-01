/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdint.h>
#include <string.h>
#include "esp_err.h"
static inline esp_err_t esp_efuse_mac_get_default(uint8_t *mac)
{
    static const uint8_t host_mac[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    memcpy(mac, host_mac, sizeof(host_mac));
    return ESP_OK;
}
