/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Check whether a URL is permitted by a comma-separated host allowlist
 *
 *        Accepts only valid `http://` or `https://` URLs without embedded credentials or control
 *        characters. Allowlist entries support `*`, exact hostnames, bracketed IPv6 literals,
 *        and `.domain` / `*.domain` subdomain patterns.
 *
 * @param[in] url        URL to validate
 * @param[in] allowlist  Comma-separated list of allowed host patterns
 *
 * @return
 *       - true   url is valid and matches an entry in allowlist
 *       - false  url or allowlist is NULL, url is malformed, or no entry matches
 */
bool claw_http_url_allowed(const char *url, const char *allowlist);

/**
 * @brief Compare two URLs for matching HTTP origin (scheme, host, and effective port)
 *
 * @param[in] first   First URL
 * @param[in] second  Second URL
 *
 * @return
 *       - true   Both URLs are valid HTTP/HTTPS URLs with the same scheme, host, and port
 *       - false  Either URL is NULL or invalid, or their origins differ
 */
bool claw_http_same_origin(const char *first, const char *second);

/**
 * @brief Resolve an HTTP redirect Location header against a base URL
 *
 *        Supports absolute HTTP/HTTPS URLs, scheme-relative URLs, root-relative paths, and
 *        relative paths/queries/fragments. Disallows non-HTTP schemes and HTTPS-to-HTTP downgrades.
 *
 * @param[in]  base      Current valid HTTP/HTTPS request URL
 * @param[in]  location  Value of the HTTP Location header
 * @param[out] output    Buffer receiving the resolved URL
 * @param[in]  size      Size of output in bytes
 *
 * @return
 *       - true   Redirect resolved into a valid HTTP/HTTPS URL that fits in output
 *       - false  Invalid inputs, unsupported scheme, TLS downgrade, or output buffer too small
 */
bool claw_http_resolve_redirect(const char *base, const char *location, char *output, size_t size);

#ifdef __cplusplus
}
#endif
