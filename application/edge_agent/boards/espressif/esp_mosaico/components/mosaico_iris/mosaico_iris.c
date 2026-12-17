/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_private/esp_sys_event_app_init.h"
#include "iris_ota_support.h"

/* Start Iris in main_task immediately before app_main() so USB recovery is ready early. */
ESP_PRE_APP_MAIN_HANDLER_REGISTER(mosaico_iris_start, 250)
{
    (void)user_arg;
    (void)ctx;
    iris_ota_support_start();
    return ESP_OK;
}
