/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "image_gen_settings.h"

#include <limits.h>
#include <string.h>

#define SETTINGS_CONFIG_TYPE image_gen_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "image_gen_settings.def"
};
#undef SETTINGS_FIELD

const settings_schema_t image_gen_settings_schema = SETTINGS_SCHEMA("image_gen", "cfg_img_gen", image_gen_settings_t, fields, image_gen_settings_validate);

bool image_gen_settings_is_configured(const image_gen_settings_t *settings)
{
    if (!settings) {
        return false;
    }
    return settings->image_gen_backend_type[0] || settings->image_gen_api_key[0] ||
           settings->image_gen_model[0] || settings->image_gen_base_url[0];
}

esp_err_t image_gen_settings_validate(const void *value, const char **message)
{
    const image_gen_settings_t *config = value;
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }
    bool configured = image_gen_settings_is_configured(config);
    if (configured && (!config->image_gen_backend_type[0] || !config->image_gen_model[0] ||
                       !config->image_gen_base_url[0] ||
                       (strcmp(config->image_gen_auth_type, "none") != 0 && !config->image_gen_api_key[0]))) {
        if (message) {
            *message = "Image generation backend, model, URL and credentials must form a complete configuration";
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (config->image_gen_base_url[0] &&
            strncmp(config->image_gen_base_url, "http://", 7) != 0 &&
            strncmp(config->image_gen_base_url, "https://", 8) != 0) {
        if (message) {
            *message = "Image generation URL must use HTTP or HTTPS";
        }
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}
