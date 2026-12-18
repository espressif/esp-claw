/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief One short-lived device-chat credential
 */
typedef struct {
    const char *base_url;  /*!< Regional API URL with static lifetime */
    char *token;           /*!< Owned bearer token, release with free() */
    uint32_t lifetime_s;   /*!< Server-provided validity in seconds */
} mosaico_trial_credentials_t;

/**
 * @brief Detect the serving region and exchange a signed device challenge over HTTPS
 *
 * @note Blocking. Call on a worker, with Wi-Fi connected.
 * @param[out] out  Empty result on error, owned credentials on success
 *
 * @return
 *       - ESP_OK                     Token acquired
 *       - ESP_ERR_INVALID_ARG        NULL output
 *       - ESP_ERR_INVALID_STATE      Missing or incorrectly provisioned HMAC key
 *       - ESP_ERR_NO_MEM             Allocation failure
 *       - ESP_ERR_INVALID_RESPONSE   Invalid or oversized server response
 *       - Others                     Device, signing or HTTPS errors
 */
esp_err_t mosaico_trial_fetch(mosaico_trial_credentials_t *out);

#ifdef __cplusplus
}
#endif
