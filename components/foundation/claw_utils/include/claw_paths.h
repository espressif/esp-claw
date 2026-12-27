/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Logical filesystem roots managed by claw_paths
 */
typedef enum {
    CLAW_PATH_DATA = 0, /*!< Writable data root (e.g. FATFS or SD card mount point) */
    CLAW_PATH_SYSTEM,   /*!< Read-only system root (typically `/system`) */
    CLAW_PATH_TEMP,     /*!< Optional writable RAM-backed root for temporary files, cleared on reboot */
    CLAW_PATH_ROOT_MAX, /*!< Number of logical roots; sentinel value */
} claw_path_root_t;

/**
 * @brief Callback querying total and free capacity for a logical filesystem root
 *
 * @param[in]  ctx          User context registered with claw_paths_set_space_provider()
 * @param[out] total_bytes  Total filesystem capacity in bytes
 * @param[out] free_bytes   Available filesystem space in bytes
 *
 * @return ESP_OK on success, or an error code on failure
 */
typedef esp_err_t (*claw_path_space_provider_t)(void *ctx,
                                                uint64_t *total_bytes,
                                                uint64_t *free_bytes);

#define CLAW_BOARD_STORAGE_DEVICE_NAME "fs_board_storage"

/**
 * @brief Board-provided writable DATA storage device handle (e.g. onboard SPI NAND).
 *
 * Exposed through esp_board_manager as a custom device named CLAW_BOARD_STORAGE_DEVICE_NAME.
 */
typedef struct {
    const char *mount_point;                            /*!< Mounted DATA root path, or NULL if unavailable */
    esp_err_t init_error;                               /*!< Original mount error when mount_point is NULL */
    claw_path_space_provider_t get_space;               /*!< Optional capacity query callback */
    esp_err_t (*reset)(void *ctx);                      /*!< Optional one-shot DATA reset callback */
    void *ctx;                                          /*!< User context passed to get_space and reset */
    void (*on_unavailable)(esp_err_t error, void *ctx); /*!< Optional callback invoked when required storage fails */
    void *on_unavailable_ctx;                           /*!< Dedicated user context passed to on_unavailable */
} claw_board_storage_handle_t;

/**
 * @brief Register or clear the filesystem space provider for a logical root
 *
 * @param[in] root      Logical filesystem root
 * @param[in] provider  Space query callback, or NULL to clear the provider
 * @param[in] ctx       User context passed to provider; ignored when provider is NULL
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  root is out of range
 */
esp_err_t claw_paths_set_space_provider(claw_path_root_t root,
                                        claw_path_space_provider_t provider,
                                        void *ctx);

/**
 * @brief Query total and free bytes for a logical filesystem root
 *
 * @param[in]  root         Logical filesystem root
 * @param[out] total_bytes  Total filesystem capacity in bytes
 * @param[out] free_bytes   Available filesystem space in bytes
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    root is out of range, or total_bytes/free_bytes is NULL
 *       - ESP_ERR_INVALID_STATE  No space provider is set for root
 *       - Others                 Error returned by the registered space provider
 */
esp_err_t claw_paths_get_space(claw_path_root_t root,
                               uint64_t *total_bytes,
                               uint64_t *free_bytes);

/**
 * @brief Configure the mount path for a logical filesystem root
 *
 * @note Clears any space provider previously registered for root.
 *
 * @param[in] root  Logical filesystem root
 * @param[in] path  Non-empty mount path string copied into internal storage
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   root is out of range, or path is NULL or empty
 *       - ESP_ERR_INVALID_SIZE  path exceeds the internal root path buffer length
 */
esp_err_t claw_paths_set(claw_path_root_t root, const char *path);

/**
 * @brief Get the configured mount path for a logical filesystem root
 *
 * @param[in] root  Logical filesystem root
 *
 * @return Internal root path string, or NULL if root is out of range or unset
 */
const char *claw_paths_get(claw_path_root_t root);

/**
 * @brief Join a logical filesystem root path with an optional relative subpath
 *
 * @param[in]  root      Logical filesystem root
 * @param[in]  subpath   Relative subpath appended after `/`, or NULL/empty to copy only the root path
 * @param[out] out       Destination buffer receiving the joined path
 * @param[in]  out_size  Size of out in bytes
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  root is out of range or has not been set
 *       - ESP_ERR_INVALID_ARG    out is NULL or out_size is 0
 *       - ESP_ERR_INVALID_SIZE   Joined path does not fit in out_size
 */
esp_err_t claw_paths_join(claw_path_root_t root,
                          const char *subpath,
                          char *out,
                          size_t out_size);

#ifdef __cplusplus
}
#endif
