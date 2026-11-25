/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "settings_schema.h"
#include "claw_im_limits.h"
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "wechat_settings.def"
#undef SETTINGS_FIELD
} wechat_settings_t;
extern const settings_schema_t wechat_settings_schema;
esp_err_t wechat_settings_validate(const void *config, const char **message);
