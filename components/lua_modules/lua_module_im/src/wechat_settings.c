/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE wechat_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "wechat_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t wechat_settings_schema = SETTINGS_SCHEMA("im.wechat", "cfg_wechat", wechat_settings_t, fields, wechat_settings_validate);

esp_err_t wechat_settings_validate(const void *value, const char **message)
{
    const wechat_settings_t *config = value;
    const char *urls[] = {config->wechat_base_url, config->wechat_cdn_base_url};
    for (size_t i = 0; i < 2; ++i) {
        if (urls[i][0] && strncmp(urls[i], "https://", 8) && strncmp(urls[i], "http://", 7)) {
            if (message) {
                *message = "WeChat URLs must use HTTP or HTTPS";
            }
            return ESP_ERR_INVALID_ARG;
        }
    }
    return ESP_OK;
}
