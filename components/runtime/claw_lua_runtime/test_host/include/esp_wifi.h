/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "esp_err.h"
#include <stdint.h>
#include <string.h>
typedef enum {WIFI_AUTH_OPEN, WIFI_AUTH_WEP, WIFI_AUTH_WPA_PSK, WIFI_AUTH_WPA2_PSK, WIFI_AUTH_WPA_WPA2_PSK, WIFI_AUTH_WPA2_ENTERPRISE, WIFI_AUTH_WPA3_PSK, WIFI_AUTH_WPA2_WPA3_PSK, WIFI_AUTH_WAPI_PSK} wifi_auth_mode_t;
typedef struct {
    uint8_t bssid[6], ssid[33];
    int8_t rssi;
    uint8_t primary;
    wifi_auth_mode_t authmode;
} wifi_ap_record_t;
typedef enum {WIFI_SECOND_CHAN_NONE} wifi_second_chan_t;
static inline esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap)
{
    memset(ap, 0, sizeof(*ap));
    strcpy((char *)ap->ssid, "host wifi");
    ap->rssi = -30;
    ap->primary = 6;
    ap->authmode = WIFI_AUTH_WPA2_PSK;
    return ESP_OK;
}

static inline esp_err_t esp_wifi_get_channel(uint8_t *primary, wifi_second_chan_t *second)
{
    *primary = 6;
    *second = WIFI_SECOND_CHAN_NONE;
    return ESP_OK;
}
