/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include <stdbool.h>
#include <stdint.h>
typedef const char *esp_event_base_t;
typedef struct host_ws_t *esp_websocket_client_handle_t;
typedef struct {
    const char *data_ptr;
    int data_len;
    bool fin;
    uint8_t op_code;
    esp_websocket_client_handle_t client;
    void *user_context;
    int payload_len, payload_offset;
} esp_websocket_event_data_t;
typedef struct {
    const char *uri;
    int buffer_size, task_stack, task_prio, network_timeout_ms;
    bool disable_auto_reconnect;
    esp_err_t (*crt_bundle_attach)(void *);
    void *user_context;
} esp_websocket_client_config_t;
enum {
    WEBSOCKET_EVENT_ANY,
    WEBSOCKET_EVENT_CONNECTED,
    WEBSOCKET_EVENT_DISCONNECTED,
    WEBSOCKET_EVENT_ERROR,
    WEBSOCKET_EVENT_DATA
};
esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t *config);
esp_err_t esp_websocket_register_events(esp_websocket_client_handle_t c, int event,
                                        void (*callback)(void *, esp_event_base_t, int32_t, void *), void *ctx);
esp_err_t esp_websocket_client_start(esp_websocket_client_handle_t c);
int esp_websocket_client_send_bin(esp_websocket_client_handle_t c, const char *bytes, int length, TickType_t wait);
int esp_websocket_client_send_text(esp_websocket_client_handle_t c, const char *text, int length, TickType_t wait);
esp_err_t esp_websocket_client_destroy(esp_websocket_client_handle_t c);
