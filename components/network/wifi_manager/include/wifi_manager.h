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
 * @brief Wi-Fi manager, the single owner of the Wi-Fi driver, its netifs and the STA/SoftAP state machine
 *
 *        The station reconnects periodically while configured and the SoftAP stays reachable whenever the
 *        station is not connected. The driver is process-wide, so only one instance can exist at a time.
 */
typedef struct wifi_manager_t *wifi_manager_handle_t;

#define WIFI_MANAGER_SSID_SIZE   33 /*!< SSID buffer size, including the NUL terminator */
#define WIFI_MANAGER_IP_STR_SIZE 16 /*!< IPv4 address string buffer size, including the NUL terminator */

/**
 * @brief Wi-Fi manager construction parameters
 */
typedef struct {
    const char *ap_ssid_prefix; /*!< Prefix of the MAC-derived SoftAP SSID used when ap_ssid is empty; at most 25 bytes */
    uint8_t ap_channel;         /*!< SoftAP Wi-Fi channel, 1..13 */
    uint8_t ap_max_conn;        /*!< SoftAP maximum client count, at least 1 */
} wifi_manager_config_t;

#define WIFI_MANAGER_DEFAULT_CONFIG() { \
    .ap_ssid_prefix = "esp-claw",       \
    .ap_channel = 1,                    \
    .ap_max_conn = 4,                   \
}

/**
 * @brief Wi-Fi manager event identifiers
 */
typedef enum {
    WIFI_MANAGER_EVENT_STA_CONNECTED,    /*!< Station obtained an IPv4 address */
    WIFI_MANAGER_EVENT_STA_DISCONNECTED, /*!< Station lost its IPv4 address or link after being connected */
    WIFI_MANAGER_EVENT_AP_STARTED,       /*!< SoftAP started */
    WIFI_MANAGER_EVENT_AP_STOPPED,       /*!< SoftAP stopped */
    WIFI_MANAGER_EVENT_CONFIG_APPLIED,   /*!< Settings were applied; SSIDs or the mode may have changed */
} wifi_manager_event_id_t;

/**
 * @brief Wi-Fi manager event
 */
typedef struct {
    wifi_manager_event_id_t id; /*!< Event identifier */
    uint16_t reason;            /*!< wifi_err_reason_t for WIFI_MANAGER_EVENT_STA_DISCONNECTED, 0 otherwise */
} wifi_manager_event_t;

/**
 * @brief Wi-Fi manager event listener
 *
 * @note Runs in the default event loop task or in the task calling wifi_manager_apply_settings(). It must not
 *       block, call wifi_manager_start(), wifi_manager_apply_settings(), wifi_manager_scan_aps() or change
 *       listeners; reading the status or the SoftAP credentials is allowed.
 *
 * @param[in] event     Event, valid only during the call
 * @param[in] user_ctx  Context registered with wifi_manager_add_listener()
 */
typedef void (*wifi_manager_event_cb_t)(const wifi_manager_event_t *event, void *user_ctx);

/**
 * @brief Copied snapshot of the Wi-Fi manager runtime status
 */
typedef struct {
    bool sta_connected;                    /*!< True when the station has an IPv4 address */
    bool sta_configured;                   /*!< True when a non-empty station SSID is configured */
    bool ap_active;                        /*!< True when the SoftAP is started */
    char sta_ip[WIFI_MANAGER_IP_STR_SIZE]; /*!< Station IPv4 address, "0.0.0.0" when disconnected */
    char sta_ssid[WIFI_MANAGER_SSID_SIZE]; /*!< Connected station SSID, or the configured one while disconnected */
    int8_t sta_rssi;                       /*!< Station signal strength in dBm, 0 while disconnected */
    char ap_ip[WIFI_MANAGER_IP_STR_SIZE];  /*!< SoftAP IPv4 address */
    char ap_ssid[WIFI_MANAGER_SSID_SIZE];  /*!< Active or composed SoftAP SSID */
    const char *mode;                      /*!< Static mode name: "off", "apsta" or "sta_only" */
    uint16_t last_disconnect_reason;       /*!< wifi_err_reason_t of the latest station disconnect, 0 if none */
    esp_err_t sta_error;                   /*!< Latest station error (ESP_OK when connected, cleared on reconfigure) */
} wifi_manager_status_t;

/**
 * @brief Active SoftAP credentials snapshot
 */
typedef struct {
    char ssid[WIFI_MANAGER_SSID_SIZE]; /*!< NUL-terminated SoftAP SSID */
    char password[64];                 /*!< NUL-terminated SoftAP password, or empty string for an open AP */
} wifi_manager_ap_credentials_t;

/**
 * @brief Summary record of a scanned access point
 */
typedef struct {
    char ssid[WIFI_MANAGER_SSID_SIZE]; /*!< NUL-terminated access point SSID */
    int8_t rssi;                       /*!< Received signal strength indicator in dBm */
    uint8_t primary;                   /*!< Primary Wi-Fi channel */
    wifi_auth_mode_t authmode;         /*!< Authentication mode advertised by the access point */
} wifi_manager_scan_record_t;

/**
 * @brief Create the Wi-Fi manager and initialize the driver, default netifs, event handlers and reconnect timer
 *
 *        Initializes esp_netif and the default event loop when they are not running yet. The driver stays
 *        stopped until wifi_manager_start().
 *
 * @param[in]  config      Construction parameters, copied
 * @param[out] ret_handle  Created handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config or ret_handle is NULL, or a parameter is out of range
 *       - ESP_ERR_INVALID_STATE  Another Wi-Fi manager instance exists
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from esp_netif, esp_event, esp_timer or esp_wifi initialization
 */
esp_err_t wifi_manager_create(const wifi_manager_config_t *config, wifi_manager_handle_t *ret_handle);

/**
 * @brief Stop the driver and release every resource of the Wi-Fi manager
 *
 * @note Listeners must not be running; the default event loop and esp_netif stay initialized.
 *
 * @param[in] handle  Wi-Fi manager handle, NULL is ignored
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from esp_wifi_deinit(); the handle is released anyway
 */
esp_err_t wifi_manager_delete(wifi_manager_handle_t handle);

/**
 * @brief Apply the initial settings and start the driver
 *
 *        Starts in APSTA. The station stays idle without an SSID and connects in the background otherwise.
 *
 * @param[in] handle    Wi-Fi manager handle
 * @param[in] settings  Settings, copied
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or settings is NULL, or settings fail validation
 *       - ESP_ERR_INVALID_STATE  The driver is already started
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from esp_wifi_set_mode(), esp_wifi_set_config() or esp_wifi_start()
 */
esp_err_t wifi_manager_start(wifi_manager_handle_t handle, const wifi_settings_t *settings);

/**
 * @brief Mode for wifi_manager_apply_settings()
 */
typedef enum {
    WIFI_MANAGER_APPLY_DIRECT = 0,       /*!< Install settings and connect/retry in the background without blocking */
    WIFI_MANAGER_APPLY_TEST_AND_RESTORE, /*!< Test changed station credentials and auto-restore previous settings on failure */
} wifi_manager_apply_mode_t;

/**
 * @brief Validate and apply settings at runtime
 *
 *        In WIFI_MANAGER_APPLY_DIRECT mode, settings are installed immediately and failed driver setup
 *        or station connections retry in the background. In WIFI_MANAGER_APPLY_TEST_AND_RESTORE mode,
 *        changed station credentials are tested while keeping the previous SoftAP open; on failure, the
 *        previous settings are restored before returning the error. Serialized with scans.
 *
 * @param[in] handle    Wi-Fi manager handle
 * @param[in] settings  Settings, copied
 * @param[in] mode      Apply mode
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or settings is NULL, mode is invalid, or settings fail validation
 *       - ESP_ERR_WIFI_PASSWORD  The new network rejected the credentials or its security is incompatible
 *       - ESP_ERR_WIFI_SSID      The new network was not found
 *       - ESP_ERR_TIMEOUT        The new network did not provide an address within the test window
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from esp_wifi APIs
 */
esp_err_t wifi_manager_apply_settings(wifi_manager_handle_t handle, const wifi_settings_t *settings,
                                      wifi_manager_apply_mode_t mode);

/**
 * @brief Wait until the station obtains an IPv4 address
 *
 * @param[in] handle      Wi-Fi manager handle
 * @param[in] timeout_ms  Maximum wait time in milliseconds, UINT32_MAX waits indefinitely
 *
 * @return
 *       - ESP_OK                 The station has an IPv4 address
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  The station is not configured
 *       - ESP_ERR_TIMEOUT        Timed out
 */
esp_err_t wifi_manager_wait_connected(wifi_manager_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Register an event listener
 *
 * @param[in] handle    Wi-Fi manager handle
 * @param[in] cb        Listener
 * @param[in] user_ctx  Borrowed context passed to cb until the listener is removed
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or cb is NULL
 *       - ESP_ERR_INVALID_STATE  The same cb and user_ctx pair is already registered
 *       - ESP_ERR_NO_MEM         All listener slots are in use
 */
esp_err_t wifi_manager_add_listener(wifi_manager_handle_t handle, wifi_manager_event_cb_t cb, void *user_ctx);

/**
 * @brief Remove an event listener, waiting for a running dispatch to finish
 *
 * @note Must not be called from a listener.
 *
 * @param[in] handle    Wi-Fi manager handle
 * @param[in] cb        Listener passed to wifi_manager_add_listener()
 * @param[in] user_ctx  Context passed to wifi_manager_add_listener()
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or cb is NULL
 *       - ESP_ERR_NOT_FOUND      The listener is not registered
 */
esp_err_t wifi_manager_remove_listener(wifi_manager_handle_t handle, wifi_manager_event_cb_t cb, void *user_ctx);

/**
 * @brief Copy the current runtime status
 *
 * @param[in]  handle  Wi-Fi manager handle
 * @param[out] status  Status snapshot
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or status is NULL
 */
esp_err_t wifi_manager_get_status(wifi_manager_handle_t handle, wifi_manager_status_t *status);

/**
 * @brief Read the active SoftAP SSID and password
 *
 * @param[in]  handle       Wi-Fi manager handle
 * @param[out] credentials  SoftAP credentials
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or credentials is NULL
 *       - ESP_ERR_INVALID_STATE  The SoftAP is not active
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from esp_wifi_get_config()
 */
esp_err_t wifi_manager_get_ap_credentials(wifi_manager_handle_t handle, wifi_manager_ap_credentials_t *credentials);

/**
 * @brief Get the SoftAP network interface
 *
 * @param[in] handle  Wi-Fi manager handle
 *
 * @return SoftAP esp_netif owned by the manager, or NULL when handle is NULL
 */
esp_netif_t *wifi_manager_get_ap_netif(wifi_manager_handle_t handle);

/**
 * @brief Scan for nearby access points, blocking until the scan completes
 *
 *        Scanning uses the existing APSTA or STA mode.
 *
 * @param[in]  handle       Wi-Fi manager handle
 * @param[out] records      Caller-supplied array receiving the records
 * @param[in]  max_records  Capacity of records, greater than 0
 * @param[out] out_count    Number of records written
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, records or out_count is NULL, or max_records is 0
 *       - ESP_ERR_INVALID_STATE  The driver is not started, or a scan or settings apply is in progress
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from esp_wifi mode or scan APIs
 */
esp_err_t wifi_manager_scan_aps(wifi_manager_handle_t handle, wifi_manager_scan_record_t *records,
                                uint16_t max_records, uint16_t *out_count);

/**
 * @brief Classify a station disconnect reason the way wifi_manager_apply_settings() reports failures
 *
 * @param[in] reason  wifi_err_reason_t value, such as wifi_manager_status_t::last_disconnect_reason
 *
 * @return
 *       - ESP_OK                 reason is 0
 *       - ESP_ERR_WIFI_PASSWORD  Authentication or handshake failure, or no AP with a compatible security mode
 *       - ESP_ERR_WIFI_SSID      No AP with the SSID was found
 *       - ESP_FAIL               Any other reason
 */
esp_err_t wifi_manager_reason_to_error(uint16_t reason);

/**
 * @brief Get the lowercase name of an authentication mode, such as "wpa2_psk"
 *
 * @param[in] mode  Authentication mode
 *
 * @return Static name, "unknown" for modes without a name
 */
const char *wifi_manager_auth_mode_name(wifi_auth_mode_t mode);

#ifdef __cplusplus
}
#endif
