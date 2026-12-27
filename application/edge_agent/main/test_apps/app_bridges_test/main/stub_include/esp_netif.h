/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef struct esp_netif_obj {
    int unused;
} esp_netif_t;

typedef struct {
    uint32_t addr;
} esp_ip4_addr_t;

typedef struct {
    esp_ip4_addr_t ip, netmask, gw;
} esp_netif_ip_info_t;

#define IPSTR "%u.%u.%u.%u"
#define IP2STR(ip) (unsigned)((ip)->addr & 255), (unsigned)(((ip)->addr >> 8) & 255), (unsigned)(((ip)->addr >> 16) & 255), (unsigned)(((ip)->addr >> 24) & 255)

static inline esp_netif_t *esp_netif_get_handle_from_ifkey(const char *name)
{
    (void)name;
    static esp_netif_t netif;
    return &netif;
}

static inline esp_err_t esp_netif_get_ip_info(esp_netif_t *netif, esp_netif_ip_info_t *ip)
{
    (void)netif;
    *ip = (esp_netif_ip_info_t) {
        .ip.addr = 0x0100007f, .netmask.addr = 0xffffff, .gw.addr = 0x0100007f
    };
    return ESP_OK;
}
