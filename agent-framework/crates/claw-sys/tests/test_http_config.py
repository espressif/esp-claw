#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Run the real HTTP adapter against shifted SDK layouts, without a device."""
from pathlib import Path
import subprocess
import tempfile

CSRC = Path(__file__).resolve().parents[1] / 'csrc'
# Model the SDK contract independently of the stable Rust struct, including
# optional fields inserted before the callbacks and a larger SDK-only tail.
SDK = r'''
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
typedef void *esp_http_client_handle_t;
typedef struct { int event_id; void *user_data; } esp_http_client_event_t;
typedef int (*http_event_handle_cb)(esp_http_client_event_t *);
typedef struct {
    const char *url, *host;
    int port;
    const char *username, *password;
    int auth_type;
    const char *path, *query, *cert_pem;
    size_t cert_len;
    const char *client_cert_pem;
    size_t client_cert_len;
    const char *client_key_pem;
    size_t client_key_len;
#if TEST_NEW_SDK
    const void *client_key;
#endif
    const char *client_key_password;
    size_t client_key_password_len;
    int tls_version;
#if TEST_NEW_SDK
    uint8_t optional_ecdsa_fields[24];
#endif
    const char *user_agent;
    int method, timeout_ms;
    bool disable_auto_redirect;
    int max_redirection_count, max_authorization_retries;
    http_event_handle_cb event_handler;
    int transport_type, buffer_size, buffer_size_tx;
    void *user_data;
    bool is_async, use_global_ca_store, skip_cert_common_name_check;
    const char *common_name;
    int (*crt_bundle_attach)(void *);
    bool keep_alive_enable;
    int keep_alive_idle, keep_alive_interval, keep_alive_count;
    void *if_name;
    uint8_t future_sdk_fields[128];
} esp_http_client_config_t;
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config);
'''
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_rs_http_config.h"
static bool fail_alloc;
static int calls, ctx;
static int on_event(esp_http_client_event_t *event) { assert(event->user_data == &ctx); return 71; }
static int attach(void *arg) { return arg == &ctx ? 72 : 0; }
void *__real_calloc(size_t, size_t);
void *__wrap_calloc(size_t n, size_t size) { return fail_alloc ? NULL : __real_calloc(n, size); }
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c)
{
    ++calls;
    assert(!strcmp(c->url, "https://example.test/agent"));
    assert(c->timeout_ms == 1234 && c->method == 1);
    assert(c->buffer_size == 4096 && c->buffer_size_tx == 2048);
    assert(c->user_data == &ctx && c->is_async && c->keep_alive_enable);
    assert(c->keep_alive_idle == 33 && c->keep_alive_interval == 7 && c->keep_alive_count == 4);
    assert(!strcmp(c->client_key_password, "password") && c->client_key_password_len == 8);
    esp_http_client_event_t event = {.user_data = c->user_data};
    assert(c->event_handler(&event) == 71 && c->crt_bundle_attach(&ctx) == 72);
#if TEST_NEW_SDK
    assert(!c->client_key);
    for (size_t i = 0; i < sizeof(c->optional_ecdsa_fields); ++i) assert(!c->optional_ecdsa_fields[i]);
#endif
    for (size_t i = 0; i < sizeof(c->future_sdk_fields); ++i) assert(!c->future_sdk_fields[i]);
    return &ctx;
}
int main(void)
{
    claw_rs_http_config_t config = {
        .url = "https://example.test/agent", .method = 1, .timeout_ms = 1234,
        .client_key_password = "password", .client_key_password_len = 8,
        .buffer_size = 4096, .buffer_size_tx = 2048, .event_handler = on_event,
        .user_data = &ctx, .crt_bundle_attach = attach, .is_async = true,
        .keep_alive_enable = true, .keep_alive_idle = 33, .keep_alive_interval = 7, .keep_alive_count = 4,
    };
    memset(config.reserved, 0xA5, sizeof(config.reserved));
    assert(!claw_rs_http_client_init(NULL) && !calls);
    fail_alloc = true;
    assert(!claw_rs_http_client_init(&config) && !calls);
    fail_alloc = false;
    assert(claw_rs_http_client_init(&config) == &ctx && calls == 1);
    puts("Rust HTTP config translation: PASS");
}
'''
with tempfile.TemporaryDirectory(prefix='claw-http-config-') as directory:
    root = Path(directory)
    (root / 'esp_http_client.h').write_text(SDK)
    (root / 'test.c').write_text(TEST)
    for new_sdk in (0, 1):
        binary = root / f'test-{new_sdk}'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
            f'-DTEST_NEW_SDK={new_sdk}', '-I', str(root), '-I', str(CSRC),
            str(CSRC / 'claw_rs_http_init.c'), str(root / 'test.c'),
            '-Wl,--wrap=calloc', '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
