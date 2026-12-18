/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// WeChat JSON, CDN and long-poll transport. Single caller; callbacks must not reenter the object.
#pragma once
#include "claw_im_gateway.h"
#include "esp_http_client.h"
#define CLAW_IM_WECHAT_HTTP_URL_BYTES 2048
#define CLAW_IM_WECHAT_HTTP_JSON_BYTES (128 * 1024)
#define CLAW_IM_WECHAT_HTTP_MAX_BYTES (16 * 1024 * 1024 + 16)
#define CLAW_IM_WECHAT_HTTP_PARAM_BYTES 2048
#define CLAW_IM_WECHAT_HTTP_MAX_TIMEOUT_MS 60000
// A sink may receive bytes before final HTTP/padding validation; discard partial output on any error.
typedef esp_err_t (*claw_im_wechat_http_write_fn)(const unsigned char *bytes, size_t size, void *ctx);
typedef struct claw_im_wechat_http_t *claw_im_wechat_http_handle_t;
typedef struct {
    const char *url; // Copied; HTTPS only, no automatic redirects.
    esp_http_client_method_t method;
    uint32_t timeout_ms;       // 0 => 30 seconds; at most 60 seconds.
    bool long_poll;            // Allows one socket wait up to the request deadline instead of two seconds.
    size_t max_response_bytes; // 0 => 128 KiB, at most 16 MiB + 16 padding bytes.
    const claw_im_gateway_control_t *control; // Borrowed until delete.
    claw_im_wechat_http_write_fn write;       // Optional sink; otherwise the bounded response is collected.
    void *write_ctx;
} claw_im_wechat_http_config_t;
typedef struct {
    // On success, caller owns both allocations and releases them with free(). Body includes a trailing NUL.
    // With a sink, body is NULL and body_bytes still counts the full received body.
    char *body;
    size_t body_bytes;
    char *encrypted_param;
    int status; // May be present on failure; all other fields are zero on failure.
} claw_im_wechat_http_result_t;
esp_err_t claw_im_wechat_http_create(const claw_im_wechat_http_config_t *config, claw_im_wechat_http_handle_t *out);
esp_err_t claw_im_wechat_http_set_header(claw_im_wechat_http_handle_t h, const char *key, const char *value);
// One request per object; streamed writes must exactly match the declared size.
esp_err_t claw_im_wechat_http_open(claw_im_wechat_http_handle_t h, size_t bytes);
esp_err_t claw_im_wechat_http_write(claw_im_wechat_http_handle_t h, const void *bytes, size_t size);
esp_err_t claw_im_wechat_http_finish(claw_im_wechat_http_handle_t h, claw_im_wechat_http_result_t *out);
esp_err_t claw_im_wechat_http_request(claw_im_wechat_http_handle_t h, const void *body, size_t size,
                                      claw_im_wechat_http_result_t *out);
esp_err_t claw_im_wechat_http_delete(claw_im_wechat_http_handle_t h);
