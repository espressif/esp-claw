/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "system_ui_settings.h"
#include "system_ui_private.h"
#include "display_service.h"

#include <stdlib.h>
#include <string.h>

#define SETTINGS_CONFIG_TYPE system_ui_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "system_ui_settings.def"
};
#undef SETTINGS_FIELD
#undef SETTINGS_CONFIG_TYPE

struct system_ui_settings_change {
    system_ui_theme_change_handle_t theme;
    system_ui_language_t language;
    uint32_t generation;
    char target_theme_id[SYSTEM_UI_THEME_ID_CAPACITY];
};

static system_ui_language_t parse_language_field(const char *ui_language)
{
    return (ui_language && strcmp(ui_language, SYSTEM_UI_LANGUAGE_ZH_CN_CODE) == 0)
           ? SYSTEM_UI_LANGUAGE_ZH_CN : SYSTEM_UI_LANGUAGE_EN;
}

static esp_err_t validate_settings(const void *value, const char **message)
{
    const system_ui_settings_t *settings = value;
    const char *resolved = NULL;
    esp_err_t err = system_ui_resolve_theme_id(settings->theme_id, system_ui_runtime_scene_supported(), &resolved);
    if (err != ESP_OK) {
        if (message) {
            *message = err == ESP_ERR_NOT_SUPPORTED ? "Only the clock theme is supported" : "theme_id";
        }
        return err;
    }
    if (!settings->ui_language[0]) {
        if (message) {
            *message = "A display language is required";
        }
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t system_ui_prepare_settings(const void *next, system_ui_settings_change_handle_t *out)
{
    const system_ui_settings_t *settings = next;
    if (!settings || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;

    system_ui_settings_snapshot_t snap = {0};
    esp_err_t err = system_ui_runtime_snapshot_for_settings(&snap);
    if (err != ESP_OK) {
        return err;
    }

    const char *target_id = NULL;
    err = system_ui_resolve_theme_id(settings->theme_id, snap.scene_supported, &target_id);
    if (err != ESP_OK) {
        return err;
    }

    bool theme_changed = strcmp(snap.current_theme_id, target_id) != 0 || snap.theme_error != ESP_OK;
    system_ui_settings_change_handle_t change = calloc(1, sizeof(*change));
    if (!change) {
        return ESP_ERR_NO_MEM;
    }
    change->language = parse_language_field(settings->ui_language);
    change->generation = snap.generation;
    strlcpy(change->target_theme_id, target_id, sizeof(change->target_theme_id));
    // Skip decoding while an exclusive app owns the display; Home syncs on resume.
    if (theme_changed && !display_service_has_exclusive_session()) {
        err = system_ui_prepare_home_theme(target_id, &change->theme);
        if (err != ESP_OK) {
            free(change);
            change = NULL;
            return err;
        }
    }
    *out = change;
    return ESP_OK;
}

esp_err_t system_ui_finish_settings(system_ui_settings_change_handle_t change, bool apply)
{
    if (!change) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    if (apply) {
        err = system_ui_runtime_apply_settings(change->generation,
                                               change->theme,
                                               change->target_theme_id,
                                               change->language);
    }
    if (change->theme) {
        (void)system_ui_finish_home_theme(change->theme, false);
        change->theme = NULL;
    }
    free(change);
    change = NULL;
    return err;
}

const settings_schema_t system_ui_settings_schema = SETTINGS_SCHEMA("system_ui", "cfg_system_ui", system_ui_settings_t, fields, validate_settings);
