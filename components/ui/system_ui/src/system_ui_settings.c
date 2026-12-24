/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "system_ui_settings.h"
#include "system_ui_private.h"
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
    bool theme_changed;
};

static system_ui_language_t parse_language_field(const char *ui_language)
{
    return (ui_language && strcmp(ui_language, SYSTEM_UI_LANGUAGE_ZH_CN_CODE) == 0)
           ? SYSTEM_UI_LANGUAGE_ZH_CN : SYSTEM_UI_LANGUAGE_EN;
}

static esp_err_t validate_settings(const void *value, const char **message)
{
    const system_ui_settings_t *settings = value;
    if (!system_ui_theme_id_valid(settings->theme_id)) {
        if (message) {
            *message = "theme_id";
        }
        return ESP_ERR_INVALID_ARG;
    }
    // Clock-only displays accept the built-in default so language-only updates still succeed.
    if (!s_ui.scene_supported && !system_ui_theme_id_is_clock_default(settings->theme_id)) {
        if (message) {
            *message = "Only the clock theme is supported";
        }
        return ESP_ERR_NOT_SUPPORTED;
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
    esp_err_t err = system_ui_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (!s_ui.started || s_ui.event_task_stop) {
        system_ui_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    const char *current_id = system_ui_home_theme_info(&s_ui.home_theme)->id;
    const char *target_id = settings->theme_id[0] ? settings->theme_id : SYSTEM_UI_THEME_ID_CLOCK;
    bool clock_default = !s_ui.scene_supported && system_ui_theme_id_is_clock_default(target_id);
    bool theme_changed = !clock_default &&
                         (strcmp(current_id, target_id) != 0 || s_ui.home_theme_error != ESP_OK);
    uint32_t generation = s_ui.generation;
    system_ui_unlock();

    system_ui_settings_change_handle_t change = calloc(1, sizeof(*change));
    if (!change) {
        return ESP_ERR_NO_MEM;
    }
    change->language = parse_language_field(settings->ui_language);
    change->generation = generation;
    change->theme_changed = theme_changed;
    if (theme_changed) {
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
        err = system_ui_lock();
        if (err == ESP_OK) {
            if (!s_ui.started || s_ui.event_task_stop || change->generation != s_ui.generation) {
                err = ESP_ERR_INVALID_STATE;
            } else {
                if (change->theme_changed && change->theme) {
                    err = system_ui_home_commit_theme_locked(change->theme);
                }
                if (err == ESP_OK) {
                    system_ui_apply_language_locked(change->language);
                }
            }
            system_ui_unlock();
        }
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
