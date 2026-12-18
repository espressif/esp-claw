/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "claw_im_gateway.h"
#include "claw_paths.h"
#include "claw_task.h"
#include "esp_http_client.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "wechat_api.h"
#include "wechat_download.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    esp_http_client_handle_t (*init)(const esp_http_client_config_t *config);
    esp_err_t (*cleanup)(esp_http_client_handle_t client);
    esp_err_t (*close)(esp_http_client_handle_t client);
    esp_err_t (*set_timeout_ms)(esp_http_client_handle_t client, int timeout_ms);
    esp_err_t (*set_header)(esp_http_client_handle_t client, const char *key, const char *value);
    esp_err_t (*set_post_field)(esp_http_client_handle_t client, const char *data, int len);
    esp_err_t (*perform)(esp_http_client_handle_t client);
    int (*get_status_code)(esp_http_client_handle_t client);
    esp_err_t (*open)(esp_http_client_handle_t client, int write_len);
    int (*write)(esp_http_client_handle_t client, const char *buffer, int len);
    int64_t (*fetch_headers)(esp_http_client_handle_t client);
    int (*read)(esp_http_client_handle_t client, char *buffer, int len);
    bool (*is_complete)(esp_http_client_handle_t client);
} im_http_mock_ops_t;

typedef struct {
    esp_websocket_client_handle_t (*init)(const esp_websocket_client_config_t *config);
    esp_err_t (*register_events)(esp_websocket_client_handle_t client, esp_websocket_event_id_t event,
                                 esp_event_handler_t event_handler, void *event_handler_arg);
    esp_err_t (*start)(esp_websocket_client_handle_t client);
    int (*send_bin)(esp_websocket_client_handle_t client, const char *data, int len, TickType_t timeout);
    int (*send_text)(esp_websocket_client_handle_t client, const char *data, int len, TickType_t timeout);
    esp_err_t (*destroy)(esp_websocket_client_handle_t client);
} im_ws_mock_ops_t;

typedef struct {
    esp_err_t (*poll)(claw_im_wechat_api_handle_t api, const char *cursor, uint32_t timeout_ms,
                      const claw_im_gateway_control_t *control, cJSON **out);
    esp_err_t (*send_text)(claw_im_wechat_api_handle_t api, const claw_im_gateway_message_t *message,
                           const char *context_token);
    esp_err_t (*send_image)(claw_im_wechat_api_handle_t api, const claw_im_gateway_media_t *media,
                            const char *context_token);
    esp_err_t (*download_file)(const claw_im_wechat_download_config_t *config, size_t *out_bytes);
} im_wechat_backend_ops_t;

typedef struct {
    void (*fn)(void *arg);
    void *arg;
    SemaphoreHandle_t done;
    StaticSemaphore_t done_storage;
} im_mock_task_t;

void im_mock_set_http_ops(const im_http_mock_ops_t *ops);
void im_mock_set_ws_ops(const im_ws_mock_ops_t *ops);
void im_mock_set_wechat_backend_ops(const im_wechat_backend_ops_t *ops);
void im_mock_set_paths_root(const char *root);
void im_mock_set_time_fn(int64_t (*fn)(void));
void im_mock_set_random_fn(uint32_t (*fn)(void));
void im_mock_set_fill_random_fn(void (*fn)(void *buf, size_t len));
void im_mock_set_err_name_fn(const char *(*fn)(esp_err_t err));
void im_mock_set_read_hook(ssize_t (*fn)(int fd, void *out, size_t n));
void im_mock_set_task_gate(bool (*allow_create)(const claw_task_config_t *config, TaskHandle_t *out));
void im_mock_set_aes_failure(int failure_mode);

void im_mock_alloc_reset(void);
bool im_mock_alloc_set_track_largest(bool track);
int im_mock_alloc_set_budget(int budget);
void im_mock_alloc_start_budget(int budget);
bool im_mock_alloc_failed(void);
size_t im_mock_alloc_largest(void);
void *im_mock_real_malloc(size_t size);
void im_mock_real_free(void *ptr);
ssize_t im_mock_real_read(int fd, void *out, size_t n);

void im_mock_task_start(im_mock_task_t *task, void (*fn)(void *arg), void *arg);
void im_mock_task_join(im_mock_task_t *task);
void im_mock_wait_claw_tasks(void);
unsigned im_mock_claw_task_count(void);

void im_mock_aes128_ecb_pkcs7_encrypt(const uint8_t key[16], const uint8_t *in, size_t in_len,
                                      uint8_t *out, size_t *out_len);
void im_mock_aes128_ecb_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void im_mock_md5(const uint8_t *in, size_t len, uint8_t digest[16]);

#ifdef __cplusplus
}
#endif
