/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Compile-time guard for the stable Rust input ABI and SDK callbacks.
 * Keep this translation unit in every firmware/test component that
 * links claw-sys so an unsupported SDK fails at build time instead of passing
 * an incompatible callback or file ABI to Rust.
 */
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>

#include "esp_http_client.h"
#include "esp_idf_version.h"
#include "claw_rs_http_config.h"

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 1, 0)
#error "claw-sys requires ESP-IDF v6.1 or newer"
#endif

#if !CONFIG_LIBC_NEWLIB
#error "claw-sys archives use the Newlib ABI; set CONFIG_LIBC_NEWLIB=y"
#endif

/* Rust std's pinned libc uses Newlib's file flags. Picolibc differs. */
_Static_assert(O_APPEND == 8 && O_CREAT == 512 && O_TRUNC == 1024,
               "ESP-IDF file flags do not match Rust std's Newlib ABI");
_Static_assert(EAGAIN == 11 && EINPROGRESS == 119,
               "ESP-IDF errno values do not match claw-sys HTTP polling");

/* Without PSRAM, claw_rs_atomic.c provides the atomic libcalls instead. */
#if CONFIG_IDF_TARGET_ESP32S3 && CONFIG_SPIRAM && !CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND
#error "claw-sys ESP32-S3 archives require IDF's PSRAM-safe atomic libcalls"
#endif

/* All ESP-IDF targets supported by this repository use a 32-bit C ABI. */
_Static_assert(sizeof(void *) == 4, "claw-sys requires 32-bit ESP-IDF pointers");

/* These values are consumed by the Rust HTTP event callback. */
_Static_assert(HTTP_EVENT_ON_CONNECTED == 1,
               "ESP-IDF HTTP event ABI changed before ON_CONNECTED");
_Static_assert(HTTP_EVENT_HEADERS_SENT == 2,
               "ESP-IDF HTTP event ABI changed before HEADERS_SENT");
_Static_assert(HTTP_EVENT_ON_HEADER == 3,
               "ESP-IDF HTTP event ABI changed before ON_HEADER");
_Static_assert(HTTP_EVENT_ON_STATUS_CODE == 5,
               "ESP-IDF HTTP event ABI changed before ON_STATUS_CODE");
_Static_assert(HTTP_EVENT_ON_DATA == 6,
               "ESP-IDF HTTP event ABI changed before ON_DATA");
_Static_assert(HTTP_EVENT_ON_FINISH == 7,
               "ESP-IDF HTTP event ABI changed before ON_FINISH");
_Static_assert(ESP_ERR_HTTP_WRITE_DATA == 0x7003,
               "ESP-IDF HTTP write error ABI changed");

/*
 * These offsets mirror esp_http_client_config_t in claw-sys/src/http.rs.
 * The C adapter translates this fixed input to the selected SDK by field name;
 * SDK additions and Kconfig-dependent fields no longer shift the Rust input.
 */
_Static_assert(offsetof(claw_rs_http_config_t, url) == 0,
               "Stable Rust HTTP config ABI changed before url");
_Static_assert(offsetof(claw_rs_http_config_t, client_key_password) == 56,
               "Stable Rust HTTP config ABI changed before client_key_password");
_Static_assert(offsetof(claw_rs_http_config_t, event_handler) == 92,
               "Stable Rust HTTP config ABI changed before event_handler");
_Static_assert(offsetof(claw_rs_http_config_t, transport_type) == 96,
               "Stable Rust HTTP config ABI changed before transport_type");
_Static_assert(offsetof(claw_rs_http_config_t, buffer_size) == 100,
               "Stable Rust HTTP config ABI changed before buffer_size");
_Static_assert(offsetof(claw_rs_http_config_t, buffer_size_tx) == 104,
               "Stable Rust HTTP config ABI changed before buffer_size_tx");
_Static_assert(offsetof(claw_rs_http_config_t, user_data) == 108,
               "Stable Rust HTTP config ABI changed before user_data");
_Static_assert(offsetof(claw_rs_http_config_t, is_async) == 112,
               "Stable Rust HTTP config ABI changed before is_async");
_Static_assert(offsetof(claw_rs_http_config_t, crt_bundle_attach) == 120,
               "Stable Rust HTTP config ABI changed before crt_bundle_attach");
_Static_assert(offsetof(claw_rs_http_config_t, keep_alive_enable) == 124,
               "Stable Rust HTTP config ABI changed before keep_alive_enable");

/* Retain the reserved bytes so existing prebuilt archives remain compatible. */
_Static_assert(sizeof(claw_rs_http_config_t) == 208,
               "Stable Rust HTTP config size changed");

/* The SDK passes esp_http_client_event_t by pointer to the Rust callback, which
 * only reads fields in the 28-byte prefix (ESP-IDF v6.2+ appends trailing fields). */
_Static_assert(sizeof(esp_http_client_event_t) >= 28, "ESP-IDF HTTP event prefix truncated");
_Static_assert(offsetof(esp_http_client_event_t, event_id) == 0, "HTTP event id moved");
_Static_assert(sizeof(((esp_http_client_event_t *)0)->event_id) == 4, "HTTP event id size changed");
_Static_assert(offsetof(esp_http_client_event_t, client) == 4, "HTTP event client moved");
_Static_assert(offsetof(esp_http_client_event_t, data) == 8, "HTTP event data moved");
_Static_assert(offsetof(esp_http_client_event_t, data_len) == 12, "HTTP event length moved");
_Static_assert(offsetof(esp_http_client_event_t, user_data) == 16, "HTTP event context moved");
_Static_assert(offsetof(esp_http_client_event_t, header_key) == 20, "HTTP event header key moved");
_Static_assert(offsetof(esp_http_client_event_t, header_value) == 24, "HTTP event header value moved");
