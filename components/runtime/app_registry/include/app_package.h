/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum number of regular files allowed in an App package
 */
#define APP_PACKAGE_MAX_FILES 64

/**
 * @brief Maximum size in bytes of any single file in an App package
 */
#define APP_PACKAGE_MAX_FILE_BYTES (512 * 1024)

/**
 * @brief Maximum combined size in bytes of all files in an App package
 */
#define APP_PACKAGE_MAX_BYTES (2 * 1024 * 1024)

/**
 * @brief Maximum byte capacity of a package-relative path, including NUL
 */
#define APP_PACKAGE_MAX_PATH 192

/**
 * @brief Maximum directory nesting depth within an App package
 */
#define APP_PACKAGE_MAX_DEPTH 8

/**
 * @brief Byte capacity of a hex CRC32 package revision string, including NUL
 */
#define APP_PACKAGE_REVISION_SIZE 9

/**
 * @brief Bounded App package inventory handle
 *
 *        Holds a sorted, validated file inventory of a package directory shared by validation,
 *        installation, and development workflows.
 */
typedef struct app_package_t *app_package_handle_t;

/**
 * @brief Configuration for scanning an App package directory
 */
typedef struct {
    const char *directory; /*!< Required filesystem path to the package root directory */
    bool include_staging;  /*!< When false, reject leftover ".part" and ".old" staging files */
} app_package_config_t;

/**
 * @brief Check whether a package-relative file path conforms to App package naming rules
 *
 * @param[in] path  Candidate relative path; NULL returns false
 *
 * @return
 *       - true   Path is non-empty, within length/depth limits, has no ".." or dot-bounded segments,
 *                and uses only [A-Za-z0-9_.-] characters
 *       - false  Path is NULL or violates package path rules
 */
bool app_package_path_valid(const char *path);

/**
 * @brief Scan and validate an App package directory into a sorted file inventory
 *
 * @param[in]  config  Package scan configuration
 * @param[out] out     Created package handle; set to NULL on error
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config, config->directory, or out is NULL, a path is invalid/case-colliding, or stat failed
 *       - ESP_ERR_NOT_FOUND      Package directory could not be opened
 *       - ESP_ERR_INVALID_STATE  Leftover ".part" or ".old" staging file found while include_staging is false
 *       - ESP_ERR_INVALID_SIZE   Non-regular file encountered or depth/count/byte limits exceeded
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t app_package_create(const app_package_config_t *config, app_package_handle_t *out);

/**
 * @brief Free an App package inventory
 *
 * @param[in] handle  Package handle; NULL is ignored
 */
void app_package_delete(app_package_handle_t handle);

/**
 * @brief Get the number of regular files in a package inventory
 *
 * @param[in] handle  Package handle; NULL returns 0
 *
 * @return Number of collected files, or 0 if handle is NULL
 */
size_t app_package_file_count(app_package_handle_t handle);

/**
 * @brief Get the total size in bytes of all files in a package inventory
 *
 * @param[in] handle  Package handle; NULL returns 0
 *
 * @return Total file bytes, or 0 if handle is NULL
 */
size_t app_package_bytes(app_package_handle_t handle);

/**
 * @brief Get the package-relative path of a file by sorted index
 *
 * @param[in] handle  Package handle
 * @param[in] index   Zero-based index below app_package_file_count()
 *
 * @return Borrowed relative path string owned by handle, or NULL if handle is NULL or index is out of range
 */
const char *app_package_file(app_package_handle_t handle, size_t index);

/**
 * @brief Compute the CRC32 revision hash over ordered relative paths and file contents
 *
 *        Intended as an optimistic concurrency revision token, not cryptographic authentication.
 *
 * @param[in]  handle  Package handle
 * @param[out] out     Output buffer receiving the 8-character lowercase hex revision and NUL terminator
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   handle or out is NULL
 *       - ESP_ERR_NO_MEM        Out of memory
 *       - ESP_ERR_INVALID_SIZE  A file exceeded APP_PACKAGE_MAX_FILE_BYTES while reading
 *       - ESP_FAIL              Failed to open, read, or close a package file
 */
esp_err_t app_package_revision(app_package_handle_t handle, char out[APP_PACKAGE_REVISION_SIZE]);

#ifdef __cplusplus
}
#endif
