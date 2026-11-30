/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
static inline void esp_log_host_discard(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

// Arguments stay referenced for unused-symbol checks but are never evaluated on the host.
#define ESP_LOG_HOST_DISCARD(tag, ...) ((void)sizeof(esp_log_host_discard((tag), __VA_ARGS__), 0))
#define ESP_LOGE(tag, ...) ESP_LOG_HOST_DISCARD(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) ESP_LOG_HOST_DISCARD(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) ESP_LOG_HOST_DISCARD(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) ESP_LOG_HOST_DISCARD(tag, __VA_ARGS__)
