/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "esp_err.h"

/**
 * @brief Prepare the platform test file system once at startup
 *
 * @param[out] root  Absolute path of the writable test root
 *
 * @return ESP_OK on success, or an error code when the root cannot be prepared
 */
esp_err_t claw_test_fs_mount(const char **root);

/**
 * @brief Recreate an empty test file system after the root could not be emptied
 *
 * @return ESP_OK on success, ESP_ERR_NOT_SUPPORTED where the root is a host directory
 */
esp_err_t claw_test_fs_format(void);
