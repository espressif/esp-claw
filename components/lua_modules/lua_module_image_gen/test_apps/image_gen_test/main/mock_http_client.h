/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int status_code;
    const uint8_t *body;
    size_t body_len;
    size_t chunk_size;      /* 0 sends the whole remaining body in one read */
    const char *location;   /* Optional Location header for redirect tests */
    bool pause_before_read; /* Hold request in-flight for concurrency/reconfigure tests */
} mock_http_reply_t;

typedef struct {
    char url[256];
    int method;
    char auth_header[128];
    char api_key_header[128];
    char goog_api_key_header[128];
    char dashscope_async_header[32];
    char content_type[128];
    int open_write_len;
    uint8_t *req_body;
    size_t req_body_len;
} mock_http_recorded_t;

void mock_http_reset(void);
void mock_http_enqueue_reply(const mock_http_reply_t *reply);
void mock_http_release_pause(void);
bool mock_http_is_paused(void);
unsigned mock_http_active(void);
size_t mock_http_record_count(void);
const mock_http_recorded_t *mock_http_record_at(size_t index);

#ifdef __cplusplus
}
#endif
