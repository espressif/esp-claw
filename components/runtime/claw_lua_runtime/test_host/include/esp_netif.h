/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef struct {
    uint32_t addr;
} esp_ip4_addr_t;
typedef struct {
    esp_ip4_addr_t ip, netmask, gw;
} esp_netif_ip_info_t;
typedef struct {
    int unused;
} esp_netif_t;
typedef esp_err_t (*esp_netif_callback_fn)(void *ctx);
#define IPSTR "%u.%u.%u.%u"
#define IP2STR(ip) (unsigned)((ip)->addr&255),(unsigned)(((ip)->addr>>8)&255),(unsigned)(((ip)->addr>>16)&255),(unsigned)(((ip)->addr>>24)&255)
static inline esp_netif_t *esp_netif_next_unsafe(esp_netif_t *netif)
{
    static esp_netif_t host_netif;
    return netif ? NULL : &host_netif;
}

static inline size_t esp_netif_get_nr_of_ifs(void)
{
    return 1;
}

static inline esp_err_t esp_netif_tcpip_exec(esp_netif_callback_fn fn, void *ctx)
{
    return fn(ctx);
}

static inline const char *esp_netif_get_ifkey(esp_netif_t *netif)
{
    (void)netif;
    return "WIFI_STA_DEF";
}

static inline const char *esp_netif_get_desc(esp_netif_t *netif)
{
    (void)netif;
    return "sta";
}

static inline bool esp_netif_is_netif_up(esp_netif_t *netif)
{
    (void)netif;
    return true;
}

static inline esp_err_t esp_netif_get_mac(esp_netif_t *netif, uint8_t mac[])
{
    (void)netif;
    memset(mac, 0x02, 6);
    return ESP_OK;
}

static inline esp_err_t esp_netif_get_ip_info(esp_netif_t *netif, esp_netif_ip_info_t *ip)
{
    (void)netif;
    *ip = (esp_netif_ip_info_t) {
        .ip.addr = 0x0100007f, .netmask.addr = 0xffffff, .gw.addr = 0x0100007f
    };
    return ESP_OK;
}
