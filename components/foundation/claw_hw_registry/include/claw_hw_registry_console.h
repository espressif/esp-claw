/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_hw_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the `hwmap` console command
 *
 * @note The borrowed registry must outlive the console.
 *
 * @param[in] registry  Hardware registry handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  registry is NULL
 *       - Others               Error from esp_console_cmd_register()
 */
esp_err_t claw_hw_registry_console_register(claw_hw_registry_handle_t registry);

#ifdef __cplusplus
}
#endif
