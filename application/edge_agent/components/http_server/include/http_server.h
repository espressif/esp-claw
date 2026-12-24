/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_config.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HTTP_SERVER_WIFI_IP_SIZE   16 /*!< IPv4 address string buffer size, including the NUL terminator */
#define HTTP_SERVER_WIFI_SSID_SIZE 33 /*!< SSID buffer size, including the NUL terminator */
#define HTTP_SERVER_WIFI_MODE_SIZE 16 /*!< Wi-Fi mode label buffer size, including the NUL terminator */

/**
 * @brief Wi-Fi connection and SoftAP status snapshot
 */
typedef struct {
    esp_err_t sta_error;                         /*!< Latest station error (ESP_OK when connected or cleared) */
    bool wifi_connected;                         /*!< True when STA interface is connected */
    char ip[HTTP_SERVER_WIFI_IP_SIZE];           /*!< STA IP address, or empty */
    char sta_ssid[HTTP_SERVER_WIFI_SSID_SIZE];   /*!< Connected or configured STA SSID, or empty */
    int8_t sta_rssi;                             /*!< STA signal strength in dBm, 0 while disconnected */
    bool ap_active;                              /*!< True when SoftAP interface is active */
    char ap_ssid[HTTP_SERVER_WIFI_SSID_SIZE];    /*!< SoftAP SSID, or empty */
    char ap_ip[HTTP_SERVER_WIFI_IP_SIZE];        /*!< SoftAP IP address, or empty */
    char wifi_mode[HTTP_SERVER_WIFI_MODE_SIZE];  /*!< Wi-Fi mode label, or empty */
} http_server_wifi_status_t;

/**
 * @brief Platform service callbacks provided to the HTTP server
 */
typedef struct {
    esp_err_t (*get_wifi_status)(http_server_wifi_status_t *status); /*!< Query current Wi-Fi status. Required */
    esp_err_t (*restart_device)(void);                               /*!< Trigger a device reboot. Optional */
    esp_err_t (*reload_skills)(void);                                /*!< Reload the Agent skill registry. Optional */
} http_server_services_t;

/**
 * @brief Forward declaration of the agent host handle
 */
typedef struct agent_host_t *agent_host_handle_t;

/**
 * @brief Forward declaration of the IM gateway handle
 */
typedef struct claw_im_gateway_t *claw_im_gateway_handle_t;

/**
 * @brief Forward declaration of the local IM transport handle
 */
typedef struct claw_im_local_t *claw_im_local_handle_t;

/**
 * @brief Forward declaration of the IM catalog handle
 */
typedef struct claw_im_catalog_t *claw_im_catalog_handle_t;

/**
 * @brief Forward declaration of the WeChat QR login handle
 */
typedef struct claw_im_wechat_qr_t *claw_im_wechat_qr_handle_t;

/**
 * @brief Forward declaration of the event router handle
 */
typedef struct claw_event_router_t *claw_event_router_handle_t;

/**
 * @brief Forward declaration of a service reference handle
 */
typedef struct claw_service_ref_t *claw_service_ref_handle_t;

/**
 * @brief Borrowed application services exposed to HTTP handlers
 *
 *        Pointers are valid only while a runtime lease acquired via http_server_runtime_lease_t is held.
 */
typedef struct {
    agent_host_handle_t agent;           /*!< Agent host handle */
    claw_im_gateway_handle_t gateway;    /*!< IM gateway handle */
    claw_im_local_handle_t local;        /*!< Local IM transport handle */
    claw_im_catalog_handle_t catalog;    /*!< IM catalog handle */
    claw_im_wechat_qr_handle_t wechat_qr; /*!< WeChat QR login handle; NULL when WeChat login is not compiled in */
    claw_event_router_handle_t router;   /*!< Event router handle; NULL when the event router is not compiled in */
    claw_service_ref_handle_t scheduler; /*!< Scheduler reference; NULL when not compiled in */
    claw_service_ref_handle_t pkg;       /*!< Skills Lab package manager reference; NULL when not compiled in */
} http_server_runtime_t;

/**
 * @brief Runtime lease callbacks for accessing application services safely
 */
typedef struct {
    const http_server_runtime_t *(*acquire)(void *ctx); /*!< Acquire a runtime lease; returns NULL while unavailable. Required */
    void (*release)(void *ctx);                         /*!< Release a lease; called once per non-NULL acquire. Required */
    void *ctx;                                          /*!< Borrowed context passed to acquire and release */
} http_server_runtime_lease_t;

/**
 * @brief HTTP configuration server initialization parameters
 */
typedef struct {
    const char *storage_base_path;       /*!< Absolute mount root path for file browsing; must start with '/'. Required */
    const char *system_base_path;        /*!< Absolute mount root path of the read-only system partition; must start with '/'. Required */
    const char *board_name;              /*!< Board identifier reported by /api/status; static string, may be NULL */
    app_config_handle_t settings;        /*!< Borrowed application configuration handle. Required */
    http_server_services_t services;     /*!< Platform service callbacks */
    http_server_runtime_lease_t runtime; /*!< Runtime service lease callbacks. Required */
} http_server_config_t;

/**
 * @brief Initialize the HTTP server module state
 *
 *        Stores configuration and generates a per-boot identifier without starting the server.
 *
 * @param[in] config  Server configuration, copied by the module
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config is NULL, storage_base_path is invalid, or required handles/callbacks are NULL
 */
esp_err_t http_server_init(const http_server_config_t *config);

/**
 * @brief Start the HTTP server and register all routes
 *
 *        No-op returning ESP_OK if the server is already running.
 *
 * @return
 *       - ESP_OK  Server started or already running
 *       - Others  Error from httpd_start() or route/error handler registration
 */
esp_err_t http_server_start(void);

/**
 * @brief Stop the HTTP server and release Web IM stream state
 *
 *        No-op returning ESP_OK if the server is not running.
 *
 * @return
 *       - ESP_OK  Server stopped or not running
 *       - Others  Error from httpd_stop()
 */
esp_err_t http_server_stop(void);

/**
 * @brief Subscribe Web IM handlers to the running application services
 *
 * @note Call after the application runtime has started.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Application runtime lease is unavailable
 *       - Others                 Error from claw_im_local_register_cb() or Web IM stream binding
 */
esp_err_t http_server_webim_bind_im(void);

#ifdef __cplusplus
}
#endif
