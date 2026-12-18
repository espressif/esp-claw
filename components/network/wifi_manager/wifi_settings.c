/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "sdkconfig.h"
#include "wifi_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE wifi_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "wifi_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t wifi_settings_schema = SETTINGS_SCHEMA("wifi", "cfg_wifi", wifi_settings_t, fields, wifi_settings_validate);

esp_err_t wifi_settings_validate(const void *value, const char **message)
{
    const wifi_settings_t *config = value;
    size_t sta = strlen(config->wifi_password), ap = strlen(config->ap_password);
    if ((sta && (sta < 8 || sta > 63)) || (ap && (ap < 8 || ap > 63))) {
        if (message) {
            *message = "Wi-Fi passwords must be empty or 8..63 bytes";
        }
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}
