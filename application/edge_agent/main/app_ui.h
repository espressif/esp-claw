/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// System UI glue; every function is a no-op without CONFIG_APP_SYSTEM_UI_ENABLE.
#pragma once

#include "app_runtime.h"
#include "wifi_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

// The launcher and task list borrow runtime until reboot.
esp_err_t app_ui_start(app_runtime_handle_t runtime);
// wifi supplies the SoftAP credentials shown while only the SoftAP is reachable.
esp_err_t app_ui_set_network_status(wifi_manager_handle_t wifi, const wifi_manager_status_t *status);
void app_ui_refresh_tasks(void);
void app_ui_reload_home(void);

#ifdef __cplusplus
}
#endif
