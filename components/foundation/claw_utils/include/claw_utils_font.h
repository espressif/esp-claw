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
 * @brief Shared or privately owned font file buffer returned by claw_utils_font_acquire()
 */
typedef struct {
    const uint8_t *bytes; /*!< Immutable font file bytes, valid until released */
    size_t size;          /*!< Buffer length in bytes */
} claw_utils_font_t;

/**
 * @brief Load a font file by VFS path, sharing active buffers via a thread-safe reference-counted cache
 *
 *        Collapses redundant separators and "." segments, and rejects ".." traversal and trailing separators.
 *        Cache entries are keyed by normalized VFS path, file size, and mtime, and freed once the
 *        last reference is released.
 *
 * @note  Same-size overwrites within the filesystem mtime granularity (for example, 2 seconds on FATFS)
 *        may still hit an active cached entry until the last reference is released.
 *
 * @param[in]  path  VFS path to the font file
 * @param[out] out   Output font buffer handle; release with claw_utils_font_release()
 *
 * @return
 *       - ESP_OK                Font bytes acquired
 *       - ESP_ERR_INVALID_ARG   path is NULL/empty, out is NULL, or path contains ".."
 *       - ESP_ERR_INVALID_SIZE  Empty file, file exceeds 16 MiB, or path too long
 *       - ESP_ERR_NOT_FOUND     Font file not found
 *       - ESP_ERR_NO_MEM        Out of memory
 *       - Others                Filesystem error
 */
esp_err_t claw_utils_font_acquire(const char *path, claw_utils_font_t *out);

/**
 * @brief Release a font buffer acquired by claw_utils_font_acquire() and clear the handle
 *
 * @param[in,out] font  Font handle to release; safe to pass NULL or an already-released handle
 */
void claw_utils_font_release(claw_utils_font_t *font);

#ifdef __cplusplus
}
#endif
