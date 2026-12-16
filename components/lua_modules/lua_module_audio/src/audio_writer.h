/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "audio_encoding.h"

typedef struct audio_writer *audio_writer_handle_t;
esp_err_t audio_writer_create(const char *path, const audio_encoding_config_t *config, audio_writer_handle_t *out);
void audio_writer_delete(audio_writer_handle_t writer);
esp_err_t audio_writer_write(audio_writer_handle_t writer, const void *pcm, size_t bytes);
esp_err_t audio_writer_finish(audio_writer_handle_t writer);
int audio_writer_info(lua_State *L, audio_writer_handle_t writer);
int audio_writer_status(lua_State *L, audio_writer_handle_t writer);
audio_encoding_kind_t audio_writer_kind(lua_State *L, int index, const char *path);
void audio_register_writer(lua_State *L);
int lua_audio_writer_new(lua_State *L);
