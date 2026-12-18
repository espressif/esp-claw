/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "audio_core.h"

#define AUDIO_ENCODER_MAX_INPUT_BYTES (16 * 1024)

typedef enum { AUDIO_ENCODING_WAV, AUDIO_ENCODING_AAC, AUDIO_ENCODING_OPUS } audio_encoding_kind_t;
typedef enum { AUDIO_ENCODING_OPEN, AUDIO_ENCODING_FINISHED, AUDIO_ENCODING_FAILED } audio_encoding_state_t;
typedef enum { AUDIO_OPUS_APP_VOIP = 0, AUDIO_OPUS_APP_AUDIO = 1, AUDIO_OPUS_APP_LOWDELAY = 2 } audio_opus_application_t;

typedef struct {
    audio_encoding_kind_t kind;
    audio_format_t input;
    audio_format_t output;
    uint32_t bitrate;
    uint32_t frame_ms;
    audio_opus_application_t application;
    uint8_t complexity;
    bool vbr;
    bool fec;
    bool dtx;
} audio_encoding_config_t;

typedef struct {
    audio_encoding_state_t state;
    uint64_t input_frames;
    uint64_t padding_frames;
    uint64_t bytes;
    uint64_t packets;
    esp_err_t error;
} audio_encoding_stats_t;

typedef struct audio_encoding *audio_encoding_handle_t;
/* A borrowed packet is valid only for this synchronous callback. */
typedef esp_err_t (*audio_encoding_emit_t)(const uint8_t *data, size_t bytes, void *ctx);

esp_err_t audio_encoding_create(const audio_encoding_config_t *config, audio_encoding_handle_t *out);
void audio_encoding_delete(audio_encoding_handle_t encoding);
esp_err_t audio_encoding_write(audio_encoding_handle_t encoding, const void *pcm, size_t bytes, audio_encoding_emit_t emit, void *ctx);
esp_err_t audio_encoding_finish(audio_encoding_handle_t encoding, audio_encoding_emit_t emit, void *ctx);
esp_err_t audio_encoding_reset(audio_encoding_handle_t encoding);
const audio_encoding_config_t *audio_encoding_config(audio_encoding_handle_t encoding);
audio_encoding_stats_t audio_encoding_stats(audio_encoding_handle_t encoding);
size_t audio_encoding_block_bytes(audio_encoding_handle_t encoding);
audio_encoding_config_t audio_encoding_options(lua_State *L, int index, audio_encoding_kind_t kind, const audio_format_t *input);
const char *audio_encoding_name(audio_encoding_kind_t kind);
int audio_encoding_info(lua_State *L, audio_encoding_handle_t encoding);
int audio_encoding_status(lua_State *L, audio_encoding_handle_t encoding);
void audio_register_encoder(lua_State *L);
int lua_audio_encoder_new(lua_State *L);
