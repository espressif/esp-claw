/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "system_ui_settings.h"
#include "system_ui_private.h"
#include <string.h>

#define SETTINGS_CONFIG_TYPE system_ui_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "system_ui_settings.def"
};
#undef SETTINGS_FIELD
#undef SETTINGS_CONFIG_TYPE

static esp_err_t validate_theme(const void *value, const char **message)
{
    const system_ui_settings_t *settings = value;
    if (!system_ui_theme_id_valid(settings->theme_id)) {
        if (message) {
            *message = "theme_id";
        }
        return ESP_ERR_INVALID_ARG;
    }
    // Validate writes before the settings coordinator skips unchanged values.
    if (!s_ui.scene_supported && strcmp(settings->theme_id, SYSTEM_UI_THEME_ID_CLOCK)) {
        if (message) {
            *message = "Only the clock theme is supported";
        }
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

const settings_schema_t system_ui_settings_schema = SETTINGS_SCHEMA("system_ui", "cfg_system_ui", system_ui_settings_t, fields, validate_theme);
