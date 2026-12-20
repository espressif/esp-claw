/* SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Check whether a string starts with "http://" or "https://" (case-insensitive)
 */
bool audio_url_is_http(const char *uri);

/**
 * @brief Check whether a URI uses HTTPS (case-insensitive)
 */
bool audio_url_is_https(const char *uri);

/**
 * @brief Parse scheme, host, effective port, and path pointer from an HTTP/HTTPS URL
 */
bool audio_url_parse_origin(const char *url, char *scheme, size_t scheme_len,
                            char *host, size_t host_len, int *out_port,
                            const char **out_rest);

/**
 * @brief Compare two HTTP/HTTPS URLs for matching scheme, host, and effective port
 */
bool audio_url_same_origin(const char *a, const char *b);

/**
 * @brief Resolve an HTTP Location header value against the current URL
 */
char *audio_url_resolve_location(const char *base, const char *location);

#ifdef __cplusplus
}
#endif
