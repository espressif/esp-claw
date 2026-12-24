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
 * @brief Search order between writable DATA overrides and read-only SYSTEM fonts
 */
typedef enum {
    CLAW_FONT_SYSTEM_FIRST = 0, /*!< Check cached SYSTEM font before private DATA override */
    CLAW_FONT_DATA_FIRST,       /*!< Check private DATA override before cached SYSTEM font */
} claw_font_priority_t;

/**
 * @brief Borrowed or privately owned font file buffer returned by claw_utils_font_acquire()
 */
typedef struct {
    const uint8_t *bytes; /*!< Immutable font file bytes, valid until released */
    size_t size;          /*!< Buffer length in bytes */
} claw_utils_font_t;

/**
 * @brief Load a font file, sharing immutable SYSTEM font data via a thread-safe reference-counted cache
 *
 *        Relative paths are stripped of optional drive letters (e.g. "D:") and leading slashes,
 *        and rejected if they contain parent directory traversal ("..").
 *        Private DATA overrides are never cached.
 *
 * @param[in]  path      Font path relative to the filesystem root
 * @param[in]  priority  Lookup priority between DATA and SYSTEM roots
 * @param[out] out       Output font buffer handle; release with claw_utils_font_release()
 *
 * @return
 *       - ESP_OK                Font bytes acquired
 *       - ESP_ERR_INVALID_ARG   Invalid path, priority, or out is NULL
 *       - ESP_ERR_INVALID_SIZE  Empty file or path too long
 *       - ESP_ERR_NOT_FOUND     Font file not found under either root
 *       - ESP_ERR_NO_MEM        Out of memory
 *       - Others                Filesystem or path error
 */
esp_err_t claw_utils_font_acquire(const char *path, claw_font_priority_t priority, claw_utils_font_t *out);

/**
 * @brief Release a font buffer acquired by claw_utils_font_acquire() and clear the handle
 *
 * @param[in,out] font  Font handle to release; safe to pass NULL or an already-released handle
 */
void claw_utils_font_release(claw_utils_font_t *font);

#ifdef __cplusplus
}
#endif
