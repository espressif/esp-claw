/* SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio_playback.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct audio_source audio_source_t;

typedef struct {
    esp_err_t (*open)(audio_source_t *src, int64_t offset);
    int (*read)(audio_source_t *src, void *buf, size_t size);
    int (*seek)(audio_source_t *src, int64_t position);
    uint64_t (*size)(audio_source_t *src);
    void (*abort)(audio_source_t *src);
    void (*close)(audio_source_t *src);
    void (*destroy)(audio_source_t *src);
} audio_source_ops_t;

struct audio_source {
    const audio_source_ops_t *ops;
    void (*on_buffering)(void *ctx, bool buffering);
    void *buffering_ctx;
    audio_playback_error_t error_kind;
    esp_err_t error_code;
    int http_status;
    _Atomic bool aborted;
};

/**
 * @brief Create a local POSIX file source for a path or file:// URI
 */
esp_err_t audio_source_file_create(const char *uri, audio_source_t **out);

/**
 * @brief Create an interruptible buffered HTTP/HTTPS source
 */
esp_err_t audio_source_http_create(const audio_playback_source_t *desc, audio_source_t **out);

#ifdef __cplusplus
}
#endif
