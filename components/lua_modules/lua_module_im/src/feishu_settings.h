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
#include "feishu_settings.def"
#undef SETTINGS_FIELD
} feishu_settings_t;
extern const settings_schema_t feishu_settings_schema;
