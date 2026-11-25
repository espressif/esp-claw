/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "app_config.h"
typedef struct {
    const settings_schema_t *schema;
    const char *group;
    bool available, runtime, restart;
} app_config_provider_t;
extern const app_config_provider_t app_config_providers[];
extern const size_t app_config_provider_count;
