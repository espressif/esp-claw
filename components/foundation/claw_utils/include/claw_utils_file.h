/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Crash-safely write a buffer to a file via `.tmp` and `.bak` siblings
 *
 *        Restores an interrupted replacement first, then writes and fsyncs `<path>.tmp` and
 *        renames it over path. When the filesystem refuses to replace an existing file (FATFS),
 *        the old file is moved to `<path>.bak` until the new one is committed, so a reset at
 *        any point leaves either the old or the new content recoverable by
 *        claw_utils_file_restore_backup(). Cleans up the temporary file on error.
 *
 * @param[in] path  Non-empty destination file path
 * @param[in] data  Data buffer to write; may be NULL only when size is 0
 * @param[in] size  Number of bytes to write
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   path is NULL/empty, or data is NULL with size > 0
 *       - ESP_ERR_NO_MEM        Out of memory allocating the sibling paths
 *       - ESP_FAIL              Backup restore, file open, write, sync, close, or rename failed
 */
esp_err_t claw_utils_file_write_atomic(const char *path, const void *data, size_t size);

/**
 * @brief Recover a file left behind by an interrupted claw_utils_file_write_atomic()
 *
 *        Call before reading a file written by claw_utils_file_write_atomic(). Moves
 *        `<path>.bak` back to path when path is missing, or removes a stale backup otherwise.
 *
 * @param[in] path  Non-empty file path
 *
 * @return
 *       - ESP_OK               On success, including when there is nothing to recover
 *       - ESP_ERR_INVALID_ARG  path is NULL or empty
 *       - ESP_ERR_NO_MEM       Out of memory allocating the backup path
 *       - ESP_FAIL             path cannot be inspected or the backup cannot be restored
 */
esp_err_t claw_utils_file_restore_backup(const char *path);

#ifdef __cplusplus
}
#endif
