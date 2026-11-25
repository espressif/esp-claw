/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
bool claw_http_url_allowed(const char *url, const char *allowlist);
bool claw_http_same_origin(const char *first, const char *second);
bool claw_http_resolve_redirect(const char *base, const char *location, char *output, size_t size);
