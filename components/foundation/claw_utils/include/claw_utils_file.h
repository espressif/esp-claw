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
 * @brief Atomically write a buffer to a file via a `.tmp` sibling and rename
 *
 *        Writes, flushes, and fsyncs `<path>.tmp`, then replaces path (removing an existing
 *        target if required by the FAT backend). Cleans up the temporary file on error.
 *
 * @param[in] path  Non-empty destination file path
 * @param[in] data  Data buffer to write; may be NULL only when size is 0
 * @param[in] size  Number of bytes to write
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   path is NULL/empty, or data is NULL with size > 0
 *       - ESP_ERR_INVALID_SIZE  path length overflows when appending `.tmp`
 *       - ESP_ERR_NO_MEM        Out of memory allocating the temporary path
 *       - ESP_FAIL              File open, write, sync, close, or rename failed
 */
esp_err_t claw_utils_file_write_atomic(const char *path, const void *data, size_t size);

#ifdef __cplusplus
}
#endif
