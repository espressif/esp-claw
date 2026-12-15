/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "audio_encoding.h"

typedef struct audio_file_encoder *audio_file_encoder_handle_t;
esp_err_t audio_file_encoder_create(const char *path, const audio_encoding_config_t *config, audio_file_encoder_handle_t *out);
void audio_file_encoder_delete(audio_file_encoder_handle_t encoder);
esp_err_t audio_file_encoder_write(audio_file_encoder_handle_t encoder, const void *pcm, size_t bytes);
esp_err_t audio_file_encoder_finish(audio_file_encoder_handle_t encoder);
int audio_file_encoder_info(lua_State *L, audio_file_encoder_handle_t encoder);
audio_encoding_kind_t audio_file_encoder_kind(lua_State *L, int index, const char *path);
void audio_register_encoder(lua_State *L);
int lua_audio_encoder_new(lua_State *L);
