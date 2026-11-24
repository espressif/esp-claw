/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>

#include "app_config.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool wifi_connected;
    const char *ip;
    bool ap_active;
    const char *ap_ssid;
    const char *ap_ip;
    const char *wifi_mode;
} http_server_wifi_status_t;

typedef struct {
    esp_err_t (*get_wifi_status)(http_server_wifi_status_t *status);
    esp_err_t (*restart_device)(void);
} http_server_services_t;

typedef struct agent_host_t *agent_host_handle_t;
typedef struct claw_im_gateway_t *claw_im_gateway_handle_t;
typedef struct claw_im_local_t *claw_im_local_handle_t;
typedef struct claw_im_catalog_t *claw_im_catalog_handle_t;
typedef struct claw_im_wechat_qr_t *claw_im_wechat_qr_handle_t;
typedef struct claw_event_router_t *claw_event_router_handle_t;
typedef struct claw_service_ref_t *claw_service_ref_handle_t;

// Borrowed application services; valid only while a runtime lease is held.
typedef struct {
    agent_host_handle_t agent;
    claw_im_gateway_handle_t gateway;
    claw_im_local_handle_t local;
    claw_im_catalog_handle_t catalog;
    claw_im_wechat_qr_handle_t wechat_qr; // NULL when WeChat login is not compiled in
    claw_event_router_handle_t router;    // NULL when the event router is not compiled in
    claw_service_ref_handle_t scheduler;  // Scheduler reference; NULL when not compiled in
} http_server_runtime_t;

typedef struct {
    const http_server_runtime_t *(*acquire)(void *ctx); // NULL while the runtime is unavailable
    void (*release)(void *ctx);                         // Once per non-NULL acquire
    void *ctx;
} http_server_runtime_lease_t;

typedef struct {
    const char *storage_base_path;
    app_config_handle_t settings;
    http_server_services_t services;
    http_server_runtime_lease_t runtime; // Required
} http_server_config_t;

esp_err_t http_server_init(const http_server_config_t *config);
esp_err_t http_server_start(void);
esp_err_t http_server_stop(void);
// Subscribe Web IM to the running services; call after the runtime starts.
esp_err_t http_server_webim_bind_im(void);

#ifdef __cplusplus
}
#endif
