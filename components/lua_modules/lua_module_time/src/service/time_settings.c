/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "time_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE time_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "time_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t time_settings_schema = SETTINGS_SCHEMA("time", "cfg_time", time_settings_t, fields, time_settings_validate);

esp_err_t time_settings_validate(const void *value, const char **message)
{
    const time_settings_t *config = value;
    if (!config->time_timezone[0] || strchr(config->time_timezone, '\n')) {
        if (message) {
            *message = "A POSIX TZ string is required";
        }
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}
