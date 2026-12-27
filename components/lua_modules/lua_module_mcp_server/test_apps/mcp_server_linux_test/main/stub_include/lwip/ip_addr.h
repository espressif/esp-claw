/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdio.h>

typedef struct {
    const char *text;
} ip_addr_t;

static inline char *ipaddr_ntoa_r(const ip_addr_t *ip, char *out, int size)
{
    return snprintf(out, (size_t)size, "%s", ip->text) > 0 ? out : NULL;
}
