/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdio.h>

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

/**
 * @brief Create every missing parent directory of a file path
 *
 *        Existing directories are accepted, including FATFS mount roots that reject mkdir with EINVAL.
 *
 * @param[in] path  Non-empty file path
 *
 * @return
 *       - ESP_OK               All parent directories exist
 *       - ESP_ERR_INVALID_ARG  path is NULL or empty
 *       - ESP_ERR_NO_MEM       Out of memory copying the path
 *       - ESP_FAIL             A parent cannot be created or is not a directory
 */
esp_err_t claw_utils_file_make_parent_dirs(const char *path);

/**
 * @brief Move an unusable file aside to `<path>.corrupt` so its owner can start empty
 *
 *        Replaces an older quarantined copy, so only the latest corrupt file is kept.
 *
 * @param[in] path  Non-empty file path
 *
 * @return
 *       - ESP_OK               File moved aside
 *       - ESP_ERR_INVALID_ARG  path is NULL or empty
 *       - ESP_ERR_NO_MEM       Out of memory allocating the quarantine path
 *       - ESP_FAIL             The old copy cannot be removed or the file cannot be renamed
 */
esp_err_t claw_utils_file_quarantine(const char *path);

/**
 * @brief Create a new file for writing, failing if it already exists
 *
 *        Portable replacement for fopen(path, "wx"): picolibc ignores the `x` mode flag and
 *        would silently truncate an existing file.
 *
 * @param[in] path  Non-empty file path
 *
 * @return Stream open for writing, or NULL with errno set (EEXIST when path already exists)
 */
FILE *claw_utils_file_create_exclusive(const char *path);

/**
 * @brief Recursively delete a file or directory tree
 *
 *        A missing path is success. Symbolic links are removed, never followed. Deletion stops at
 *        the first failure, so a partial tree may remain.
 *
 * @param[in] path       Non-empty file or directory path
 * @param[in] max_depth  Maximum directory nesting below path
 *
 * @return
 *       - ESP_OK                On success, or path does not exist
 *       - ESP_ERR_INVALID_ARG   path is NULL or empty
 *       - ESP_ERR_INVALID_SIZE  The tree is nested deeper than max_depth
 *       - ESP_ERR_NO_MEM        Out of memory building child paths
 *       - ESP_FAIL              An entry cannot be inspected or removed
 */
esp_err_t claw_utils_file_remove_tree(const char *path, unsigned max_depth);

/**
 * @brief Remove a directory's contents while retaining the directory itself
 *
 *        A missing path is left absent. A non-directory at path returns ESP_ERR_INVALID_STATE
 *        instead of deleting it. Symbolic links are never followed.
 *
 * @param[in] path       Non-empty path to clear
 * @param[in] max_depth  Maximum directory nesting below path
 *
 * @return
 *       - ESP_OK                On success, or path does not exist
 *       - ESP_ERR_INVALID_ARG   path is NULL or empty
 *       - ESP_ERR_INVALID_STATE path exists and is not a directory
 *       - ESP_ERR_INVALID_SIZE  The tree is nested deeper than max_depth
 *       - ESP_ERR_NO_MEM        Out of memory building child paths
 *       - ESP_FAIL              An entry cannot be inspected or removed
 */
esp_err_t claw_utils_file_clear_directory(const char *path, unsigned max_depth);

#ifdef __cplusplus
}
#endif
