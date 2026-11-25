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
#include "esp_wifi.h"
#include "wifi_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Wi-Fi connectivity and AP state change callback
 *
 *        Invoked on STA IP acquisition/loss, AP start/stop, and immediately upon registration.
 *
 * @param[in] connected  True when the station has an IPv4 address
 * @param[in] user_ctx   Opaque context registered with wifi_manager_register_state_callback()
 */
typedef void (*wifi_manager_state_cb_t)(bool connected, void *user_ctx);

/**
 * @brief Wi-Fi manager station and SoftAP configuration
 */
typedef struct {
    const char *sta_ssid;       /*!< Station SSID, or NULL/empty for provisioning AP-only mode */
    const char *sta_password;   /*!< Station password (empty for open network, or 8..63 bytes) */
    const char *ap_ssid_prefix; /*!< Prefix for MAC-derived SoftAP SSID when ap_ssid is empty, or NULL for Kconfig default */
    const char *ap_ssid;        /*!< Explicit SoftAP SSID override, or NULL/empty to derive from prefix and MAC */
    const char *ap_password;    /*!< SoftAP password (empty for open AP, or 8..63 bytes) */
    const char *ap_behavior;    /*!< SoftAP policy: "keep", "close_on_sta", or NULL/empty for "keep" */
    uint8_t ap_channel;         /*!< SoftAP Wi-Fi channel, or 0 for Kconfig default */
    uint8_t ap_max_conn;        /*!< SoftAP maximum client count, or 0 for Kconfig default */
} wifi_manager_config_t;

/**
 * @brief Snapshot of current Wi-Fi manager runtime status
 *
 *        All string pointers reference static internal buffers and do not require freeing.
 */
typedef struct {
    bool sta_connected;   /*!< True when STA has obtained an IPv4 address */
    bool ap_active;       /*!< True when SoftAP is currently started */
    bool sta_configured;  /*!< True when a non-empty STA SSID is configured */
    const char *sta_ip;   /*!< Station IPv4 address string ("0.0.0.0" when disconnected) */
    const char *sta_ssid; /*!< Connected or configured station SSID */
    const char *ap_ip;    /*!< SoftAP IPv4 address string */
    const char *ap_ssid;  /*!< Active or composed SoftAP SSID */
    const char *mode;     /*!< Mode string: "off", "provision", "apsta", or "sta_only" */
} wifi_manager_status_t;

/**
 * @brief Active SoftAP credentials snapshot
 */
typedef struct {
    char ssid[33];     /*!< NUL-terminated SoftAP SSID */
    char password[64]; /*!< NUL-terminated SoftAP password, or empty string for an open AP */
} wifi_manager_ap_credentials_t;

/**
 * @brief Summary record for a scanned access point
 */
typedef struct {
    char ssid[33];             /*!< NUL-terminated access point SSID */
    int8_t rssi;               /*!< Received signal strength indicator in dBm */
    uint8_t primary;           /*!< Primary Wi-Fi channel */
    wifi_auth_mode_t authmode; /*!< Authentication mode advertised by the access point */
} wifi_manager_scan_record_t;

/**
 * @brief Initialize the Wi-Fi manager, netifs, event handlers and reconnect timer
 *
 *        Idempotent when already initialized.
 *
 * @return
 *       - ESP_OK          On success, or already initialized
 *       - ESP_ERR_NO_MEM  Failed to create the internal event group
 */
esp_err_t wifi_manager_init(void);

/**
 * @brief Apply initial configuration and start the Wi-Fi driver
 *
 * @param[in] config  Wi-Fi manager configuration, copied internally
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config is NULL or fails validation
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from esp_wifi_set_mode(), esp_wifi_set_config(), or esp_wifi_start()
 */
esp_err_t wifi_manager_start(const wifi_manager_config_t *config);

/**
 * @brief Validate and apply persistent Wi-Fi settings at runtime
 *
 *        When station credentials change and a non-empty SSID is configured, tests station
 *        connectivity for up to 20 seconds before updating SoftAP settings.
 *
 * @param[in] settings  Wi-Fi settings structure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  settings is NULL or fails schema validation
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - ESP_ERR_TIMEOUT      New station credentials failed to connect within the test window
 *       - Others               Error from STA configuration or esp_wifi APIs
 */
esp_err_t wifi_manager_apply_settings(const wifi_settings_t *settings);

/**
 * @brief Apply a new Wi-Fi configuration and reconnect the station when configured
 *
 *        Starts the Wi-Fi driver if it has not been started yet.
 *
 * @param[in] config  Wi-Fi manager configuration, copied internally
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config is NULL or fails validation
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from esp_wifi APIs
 */
esp_err_t wifi_manager_apply_sta_config(const wifi_manager_config_t *config);

/**
 * @brief Validate a Wi-Fi manager configuration without applying it
 *
 * @param[in] config  Configuration to validate
 *
 * @return
 *       - ESP_OK               Configuration is valid
 *       - ESP_ERR_INVALID_ARG  config is NULL, SSID/password length invalid, prefix too long, or invalid ap_behavior
 */
esp_err_t wifi_manager_validate_config(const wifi_manager_config_t *config);

/**
 * @brief Wait until the Wi-Fi station obtains an IPv4 address
 *
 * @param[in] timeout_ms  Maximum wait time in milliseconds (UINT32_MAX waits indefinitely)
 *
 * @return
 *       - ESP_OK                 Station is connected with an IPv4 address
 *       - ESP_ERR_INVALID_STATE  Station is not configured
 *       - ESP_ERR_TIMEOUT        Timed out waiting for connection
 */
esp_err_t wifi_manager_wait_connected(uint32_t timeout_ms);

/**
 * @brief Register or clear the Wi-Fi state change callback
 *
 *        Replaces any previously registered callback. If cb is non-NULL, it is invoked
 *        immediately with the current connection state.
 *
 * @param[in] cb        State callback, or NULL to unregister
 * @param[in] user_ctx  Opaque context passed to cb
 *
 * @return
 *       - ESP_OK  On success
 */
esp_err_t wifi_manager_register_state_callback(wifi_manager_state_cb_t cb, void *user_ctx);

/**
 * @brief Read a snapshot of the current Wi-Fi status
 *
 * @param[out] status  Output status struct, NULL is ignored
 */
void wifi_manager_get_status(wifi_manager_status_t *status);

/**
 * @brief Retrieve the active SoftAP SSID and password
 *
 * @param[out] credentials  Output SoftAP credentials
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    credentials is NULL
 *       - ESP_ERR_INVALID_STATE  SoftAP is not active
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from esp_wifi_get_config()
 */
esp_err_t wifi_manager_get_ap_credentials(wifi_manager_ap_credentials_t *credentials);

/**
 * @brief Get the default SoftAP network interface handle
 *
 * @return SoftAP esp_netif handle, or NULL before wifi_manager_init()
 */
esp_netif_t *wifi_manager_get_ap_netif(void);

/**
 * @brief Perform a blocking scan for nearby Wi-Fi access points
 *
 *        Temporarily switches from AP-only mode to APSTA for the scan and restores the
 *        previous mode afterward.
 *
 * @param[out] records      Caller-supplied array receiving scanned AP records
 * @param[in]  max_records  Capacity of records array (must be > 0)
 * @param[out] out_count    Number of records written
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    records or out_count is NULL, or max_records is 0
 *       - ESP_ERR_INVALID_STATE  Wi-Fi is not in AP, STA, or APSTA mode
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from esp_wifi mode or scan APIs
 */
esp_err_t wifi_manager_scan_aps(wifi_manager_scan_record_t *records,
                                uint16_t max_records,
                                uint16_t *out_count);

#ifdef __cplusplus
}
#endif
