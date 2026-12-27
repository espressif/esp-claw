/* SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio_playback.h"
#include "audio_source.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct audio_pipeline audio_pipeline_t;

typedef esp_err_t (*audio_pipeline_pcm_cb_t)(const void *pcm, size_t bytes, void *ctx);
typedef void (*audio_pipeline_info_cb_t)(const audio_playback_format_t *fmt,
                                         uint32_t bitrate, int64_t duration_ms, void *ctx);

/**
 * @brief Create a reusable demux/decode/convert pipeline handle
 */
esp_err_t audio_pipeline_create(const audio_playback_format_t *out_fmt, audio_pipeline_t **out);

/**
 * @brief Destroy pipeline handle and free all working buffers
 */
void audio_pipeline_destroy(audio_pipeline_t *pipe);

/**
 * @brief Open extractor and audio decoder for a source at start_ms
 */
esp_err_t audio_pipeline_open(audio_pipeline_t *pipe, audio_source_t *src, int64_t start_ms,
                              audio_playback_format_t *out_src_fmt, uint32_t *out_bitrate,
                              int64_t *out_duration_ms, audio_playback_error_t *out_err_kind);

/**
 * @brief Decode and convert next frame; sets *out_eos = true at clean end of stream
 */
esp_err_t audio_pipeline_step(audio_pipeline_t *pipe,
                              audio_pipeline_pcm_cb_t on_pcm,
                              audio_pipeline_info_cb_t on_info,
                              void *ctx,
                              bool *out_eos,
                              int64_t *out_position_ms,
                              audio_playback_error_t *out_err_kind);

/**
 * @brief Seek active pipeline in place to position_ms
 */
esp_err_t audio_pipeline_seek(audio_pipeline_t *pipe, int64_t position_ms);

/**
 * @brief Close active extractor, decoder, converter, and source (keeps pipeline object)
 */
void audio_pipeline_close(audio_pipeline_t *pipe);

#ifdef __cplusplus
}
#endif
