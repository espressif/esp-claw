/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "esp_err.h"
static inline esp_err_t esp_crt_bundle_attach(void *ctx)
{
    (void)ctx;
    return ESP_OK;
}
