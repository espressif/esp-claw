/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Captive portal DNS responder configuration
 */
typedef struct {
    esp_netif_t *ap_netif;   /*!< SoftAP netif used to resolve default redirect IP and configure DHCP DNS */
    uint32_t redirect_ip;    /*!< IPv4 address returned for all A queries in host byte order; 0 uses ap_netif IP */
    bool configure_dhcp_dns; /*!< If true, configure ap_netif DHCP server to advertise its IP as DNS server */
} captive_dns_config_t;

/**
 * @brief Start the UDP captive portal DNS server task
 *
 *        Idempotent when already running. Answers incoming DNS queries on UDP port 53 with
 *        the configured redirect IPv4 address.
 *
 * @param[in] config  Captive DNS configuration, copied internally
 *
 * @return
 *       - ESP_OK                 On success, or already running
 *       - ESP_ERR_INVALID_ARG    config is NULL, or redirect_ip is 0 and ap_netif is NULL
 *       - ESP_ERR_INVALID_STATE  Failed to obtain a valid IPv4 address from ap_netif
 *       - ESP_FAIL               Failed to create the DNS server task
 */
esp_err_t captive_dns_start(const captive_dns_config_t *config);

/**
 * @brief Request the captive portal DNS server task to stop
 *
 *        Signals the background task to exit on its next socket receive timeout.
 */
void captive_dns_stop(void);

#ifdef __cplusplus
}
#endif
