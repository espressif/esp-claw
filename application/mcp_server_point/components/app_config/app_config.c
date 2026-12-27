/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_config.h"

#include <stddef.h>

#include "sdkconfig.h"
#include "settings_store.h"

#define APP_CONFIG_NAMESPACE "app"

typedef struct {
    const char *key;
    const char *default_value;
    size_t offset;
    size_t size;
} app_config_field_t;

#define APP_CONFIG_FIELD(member, nvs_key, default_literal) \
    { nvs_key, default_literal, offsetof(app_config_t, member), sizeof(((app_config_t *)0)->member) }

static const app_config_field_t s_fields[] = {
    APP_CONFIG_FIELD(wifi_ssid, "wifi_ssid", CONFIG_APP_WIFI_SSID),
    APP_CONFIG_FIELD(wifi_password, "wifi_password", CONFIG_APP_WIFI_PASSWORD),
};

esp_err_t app_config_load(app_config_t *config)
{
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }
    settings_store_handle_t store = NULL;
    esp_err_t err = settings_store_create(&(settings_store_config_t) {
        .namespace_name = APP_CONFIG_NAMESPACE
    }, &store);
    for (size_t i = 0; err == ESP_OK && i < sizeof(s_fields) / sizeof(s_fields[0]); ++i) {
        err = settings_store_get_string(store, s_fields[i].key, (char *)config + s_fields[i].offset, s_fields[i].size,
                                        s_fields[i].default_value);
    }
    if (store) {
        esp_err_t delete_err = settings_store_delete(store);
        err = err == ESP_OK ? delete_err : err;
    }
    return err;
}
