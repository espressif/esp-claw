/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "esp_err.h"
#define ESP_GOTO_ON_ERROR(expression, label, tag, ...) do { (void)(tag); ret = (expression); if (ret != ESP_OK) goto label; } while (0)
#define ESP_RETURN_ON_FALSE(test, error, tag, ...) do { (void)(tag); if (!(test)) return (error); } while (0)
#define ESP_RETURN_ON_ERROR(expression, tag, ...) do { (void)(tag); esp_err_t check_err = (expression); if (check_err != ESP_OK) return check_err; } while (0)
