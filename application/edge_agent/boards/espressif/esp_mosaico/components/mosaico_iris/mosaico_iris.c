/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_private/esp_sys_event_app_init.h"
#include "esp_log.h"
#include "iris_ota_support.h"
#include "mosaico_integration.h"

static void on_storage_unavailable(esp_err_t error, void *ctx)
{
    (void)ctx;
    ESP_LOGE("mosaico_iris", "Claw storage unavailable: %s. Returning to Vibe Mode", esp_err_to_name(error));
    ESP_ERROR_CHECK_WITHOUT_ABORT(iris_ota_support_enter_recovery());
}

/* Start Iris in main_task immediately before app_main() so USB recovery is ready early. */
ESP_PRE_APP_MAIN_HANDLER_REGISTER(mosaico_iris_start, 250)
{
    (void)user_arg;
    (void)ctx;
    mosaico_integration_set_storage_unavailable_cb(on_storage_unavailable, NULL);
    iris_ota_support_start();
    return ESP_OK;
}
