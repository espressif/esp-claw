/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Bounded package inventory shared by validation, installation and development.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#define APP_PACKAGE_MAX_FILES 64
#define APP_PACKAGE_MAX_FILE_BYTES (512 * 1024)
#define APP_PACKAGE_MAX_BYTES (2 * 1024 * 1024)
#define APP_PACKAGE_MAX_PATH 192
#define APP_PACKAGE_MAX_DEPTH 8
#define APP_PACKAGE_REVISION_SIZE 9
typedef struct app_package_t *app_package_handle_t;
typedef struct {
    const char *directory;
    bool include_staging;
} app_package_config_t;
bool app_package_path_valid(const char *path);
esp_err_t app_package_create(const app_package_config_t *config, app_package_handle_t *out);
void app_package_delete(app_package_handle_t handle);
size_t app_package_file_count(app_package_handle_t handle);
size_t app_package_bytes(app_package_handle_t handle);
const char *app_package_file(app_package_handle_t handle, size_t index);
// CRC32 of ordered paths and contents; a concurrency revision, not authentication.
esp_err_t app_package_revision(app_package_handle_t handle, char out[APP_PACKAGE_REVISION_SIZE]);
