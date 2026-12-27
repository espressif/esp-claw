/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

void display_service_backlight_init(void);
void display_service_backlight_deinit(void);

#ifdef __cplusplus
}
#endif
