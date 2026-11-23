/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// System UI glue; every function is a no-op without CONFIG_APP_SYSTEM_UI_ENABLE.
#pragma once

#include <stdbool.h>
#include "app_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

// The launcher and task list borrow runtime until reboot.
esp_err_t app_ui_start(app_runtime_handle_t runtime);
esp_err_t app_ui_set_network_status(bool sta_connected, const char *ap_ssid);
void app_ui_refresh_tasks(void);
void app_ui_reload_home(void);

#ifdef __cplusplus
}
#endif
