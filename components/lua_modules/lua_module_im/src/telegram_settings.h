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
#include "telegram_settings.def"
#undef SETTINGS_FIELD
} telegram_settings_t;
extern const settings_schema_t telegram_settings_schema;
