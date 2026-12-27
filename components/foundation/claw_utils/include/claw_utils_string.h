/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdarg.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Duplicate a NUL-terminated string on the heap
 *
 * @note Caller owns the returned buffer and must release it with free().
 *
 * @param[in] src  Source string, NULL returns NULL
 *
 * @return Newly allocated copy of src, or NULL if src is NULL or allocation fails
 */
char *claw_utils_string_dup(const char *src);

/**
 * @brief Format a string into a newly allocated heap buffer using a va_list
 *
 * @note Caller owns the returned buffer and must release it with free().
 *
 * @param[in] fmt   printf-style format string
 * @param[in] args  Variable argument list matching fmt
 *
 * @return Newly allocated formatted string, or NULL if fmt is NULL, formatting fails, or out of memory
 */
char *claw_utils_string_dup_vprintf(const char *fmt, va_list args);

/**
 * @brief Format a string into a newly allocated heap buffer
 *
 * @note Caller owns the returned buffer and must release it with free().
 *
 * @param[in] fmt  printf-style format string
 * @param[in] ...  Arguments matching fmt
 *
 * @return Newly allocated formatted string, or NULL if fmt is NULL, formatting fails, or out of memory
 */
char *claw_utils_string_dup_printf(const char *fmt, ...);

/**
 * @brief Compute the longest valid UTF-8 prefix length not exceeding max_bytes
 *
 *        Stops before a multi-byte sequence that would exceed max_bytes or before any invalid
 *        UTF-8 byte sequence.
 *
 * @param[in] text       NUL-terminated UTF-8 string, NULL returns 0
 * @param[in] max_bytes  Maximum prefix length in bytes
 *
 * @return Prefix length in bytes (always <= max_bytes)
 */
size_t claw_utils_utf8_prefix_len(const char *text, size_t max_bytes);

#ifdef __cplusplus
}
#endif
