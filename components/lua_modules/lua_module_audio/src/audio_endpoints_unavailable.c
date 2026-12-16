/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"

/* Software-only builds retain the native composition API without linking codec endpoints. */
esp_err_t audio_input_create(const audio_format_t *format, uint32_t buffer_ms, audio_input_handle_t *out)
{
    if (out) {
        *out = NULL;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

void audio_input_delete(audio_input_handle_t input) {}
size_t audio_input_read(audio_input_handle_t input, void *pcm, size_t bytes)
{
    return 0;
}
esp_err_t audio_input_flush(audio_input_handle_t input)
{
    return ESP_ERR_NOT_SUPPORTED;
}
void audio_input_set_gain(audio_input_handle_t input, float gain) {}
const audio_format_t *audio_input_format(audio_input_handle_t input)
{
    return NULL;
}
claw_lua_wait_source_t audio_input_source(audio_input_handle_t input)
{
    return (claw_lua_wait_source_t) {
        .ops = &audio_closed_wait
    };
}
esp_err_t audio_input_status(audio_input_handle_t input, size_t *available, uint64_t *dropped)
{
    if (available) {
        *available = 0;
    }
    if (dropped) {
        *dropped = 0;
    }
    return ESP_ERR_NOT_SUPPORTED;
}
void audio_register_input(lua_State *L) {}
int lua_audio_input_new(lua_State *L)
{
    audio_parse_format(L, 1, true, false);
    (void)audio_option_integer(L, 1, "buffer_ms", 0, 1, AUDIO_MAX_INPUT_BUFFER_MS);
    return audio_error(L, ESP_ERR_NOT_SUPPORTED, "not_available");
}

esp_err_t audio_output_create(const audio_format_t *format, float gain, audio_output_handle_t *out)
{
    if (out) {
        *out = NULL;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

void audio_output_delete(audio_output_handle_t output) {}
esp_err_t audio_output_try_write(audio_output_handle_t output, const void *pcm, size_t bytes, size_t *written)
{
    if (written) {
        *written = 0;
    }
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t audio_output_stop(audio_output_handle_t output)
{
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t audio_output_set_gain(audio_output_handle_t output, float gain)
{
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t audio_output_status(audio_output_handle_t output, audio_mixer_track_status_t *status)
{
    return ESP_ERR_NOT_SUPPORTED;
}
const audio_format_t *audio_output_format(audio_output_handle_t output)
{
    return NULL;
}
const audio_format_t *audio_output_native_format(audio_output_handle_t output)
{
    return NULL;
}
claw_lua_wait_source_t audio_output_source(audio_output_handle_t output, bool drain)
{
    return (claw_lua_wait_source_t) {
        .ops = &audio_closed_wait
    };
}
esp_err_t audio_output_finish(audio_output_handle_t output)
{
    return ESP_ERR_NOT_SUPPORTED;
}
size_t audio_output_block_bytes(audio_output_handle_t output)
{
    return 0;
}
esp_err_t audio_output_set_notify(audio_output_handle_t output, void (*notify)(void *), void *ctx)
{
    return ESP_ERR_NOT_SUPPORTED;
}
void audio_register_output(lua_State *L) {}
int lua_audio_output_new(lua_State *L)
{
    audio_parse_format(L, 1, false, false);
    (void)audio_option_number(L, 1, "gain", 1, 0, 2);
    return audio_error(L, ESP_ERR_NOT_SUPPORTED, "not_available");
}

size_t audio_input_read_wait(lua_State *L, audio_input_handle_t input, void *pcm, size_t bytes, uint32_t timeout)
{
    return 0;
}
esp_err_t audio_output_drain(lua_State *L, audio_output_handle_t output, uint32_t timeout)
{
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t audio_input_error(audio_input_handle_t input)
{
    return ESP_ERR_NOT_SUPPORTED;
}
