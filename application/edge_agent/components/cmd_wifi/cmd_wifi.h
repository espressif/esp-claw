/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "app_config.h"
#include "wifi_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

// settings and wifi are borrowed for the lifetime of the console.
void register_wifi_command(app_config_handle_t settings, wifi_manager_handle_t wifi);

#ifdef __cplusplus
}
#endif
