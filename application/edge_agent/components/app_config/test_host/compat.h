/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stddef.h>
#include <string.h>
#include "esp_err.h"
#define CONFIG_APP_WIFI_SSID ""
#define CONFIG_APP_WIFI_PASSWORD ""
#define CONFIG_APP_SEARCH_HTTP_ALLOWLIST "*"
#define ESP_ERR_NVS_TYPE_MISMATCH 0x1103
#define ESP_ERR_NVS_INVALID_LENGTH 0x110c
#define ESP_RETURN_ON_ERROR(expr, tag, ...) do { (void)(tag); esp_err_t e_ = (expr); if (e_ != ESP_OK) return e_; } while (0)
#define ESP_RETURN_ON_FALSE(cond, err, tag, ...) do { (void)(tag); if (!(cond)) return (err); } while (0)
