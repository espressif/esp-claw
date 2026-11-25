/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Private, single-request HTTP owner shared by network providers; never retains Lua state.
#pragma once
#include "claw_im_gateway.h"
#include "cJSON.h"
#include "esp_http_client.h"
#define IM_HTTP_RESPONSE_BYTES (128 * 1024)
#define IM_HTTP_IO_BYTES 2048
#define IM_HTTP_SOCKET_MS 2000
#define IM_HTTP_REQUEST_MS 30000
typedef struct im_http_t *im_http_handle_t;
typedef struct {
    const char *url;
    esp_http_client_method_t method;
    const claw_im_gateway_control_t *control; // Borrowed until delete.
} im_http_config_t;
esp_err_t im_http_create(const im_http_config_t *config, im_http_handle_t *out);
esp_err_t im_http_set_header(im_http_handle_t h, const char *key, const char *value);
// One request per object. NULL body preserves GET; caller owns any returned tree,
// including a parsed error body on non-2xx responses.
esp_err_t im_http_request(im_http_handle_t h, const cJSON *body, cJSON **response);
esp_err_t im_http_open(im_http_handle_t h, size_t bytes);
esp_err_t im_http_write(im_http_handle_t h, const void *data, size_t bytes);
esp_err_t im_http_read_json(im_http_handle_t h, cJSON **response);
int im_http_status(im_http_handle_t h);
void im_http_delete(im_http_handle_t h);
