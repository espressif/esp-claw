/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "settings_schema.h"
#include "claw_im_limits.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief WeChat IM channel settings structure
 *
 *        Fields are generated from `wechat_settings.def`.
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "wechat_settings.def"
#undef SETTINGS_FIELD
} wechat_settings_t;

/**
 * @brief Settings schema descriptor for WeChat IM configuration
 */
extern const settings_schema_t wechat_settings_schema;

/**
 * @brief Validate a wechat_settings_t configuration struct
 *
 *        Ensures any non-empty WeChat base URL or CDN base URL starts with `http://` or `https://`.
 *
 * @param[in]  config   Pointer to a wechat_settings_t instance
 * @param[out] message  Optional pointer receiving a static validation error string on failure; may be NULL
 *
 * @return
 *       - ESP_OK               Valid configuration
 *       - ESP_ERR_INVALID_ARG  A non-empty URL does not use the HTTP or HTTPS scheme
 */
esp_err_t wechat_settings_validate(const void *config, const char **message);

#ifdef __cplusplus
}
#endif
