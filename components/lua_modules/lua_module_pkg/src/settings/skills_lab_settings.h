/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SKILLS_LAB_TOKEN_SIZE   129 /*!< Access token buffer; matches CLAW_PKG_TOKEN_MAX_LEN + 1 */
#define SKILLS_LAB_ACCOUNT_SIZE 64  /*!< Account handle buffer; matches CLAW_PKG_ACCOUNT_SIZE */

/**
 * @brief Skills Lab account settings; the access token is a secret
 *
 *        Fields are generated from `skills_lab_settings.def`.
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "skills_lab_settings.def"
#undef SETTINGS_FIELD
} skills_lab_settings_t;

/**
 * @brief Settings schema descriptor for the Skills Lab account
 */
extern const settings_schema_t skills_lab_settings_schema;

#ifdef __cplusplus
}
#endif
