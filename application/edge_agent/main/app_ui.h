/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// System UI glue; every function is a no-op without CONFIG_APP_SYSTEM_UI_ENABLE.
#pragma once

#include "app_config.h"
#include "app_runtime.h"
#include "wifi_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

// The launcher borrows runtime until reboot. UI settings apply independently of Agent startup.
esp_err_t app_ui_start(app_runtime_handle_t runtime, app_config_handle_t settings);
#if CONFIG_APP_SYSTEM_UI_ENABLE
// Submit to the same settings transaction used by the Web console. ctx borrows app_config.
esp_err_t app_ui_theme_submit(void *ctx, const char *id, uint32_t *operation);
bool app_ui_haptic_click(void);
#endif
// wifi supplies the SoftAP credentials shown while only the SoftAP is reachable.
esp_err_t app_ui_set_network_status(wifi_manager_handle_t wifi, const wifi_manager_status_t *status);
void app_ui_reload_home(void);

#ifdef __cplusplus
}
#endif
