/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include "audio_encoder.h"

#define AUDIO_UTILS_OPERATION_META "audio.utils.operation"
#define AUDIO_DECODE_DEFAULT_MAX_BYTES (2 * 1024 * 1024)

typedef struct {
    claw_lua_guard_t guard;
    audio_input_handle_t input;
    audio_output_handle_t output;
    audio_decoder_handle_t decoder;
    audio_analysis_handle_t analysis;
    audio_file_encoder_handle_t encoder;
    claw_lua_buffer_handle_t result;
    uint8_t *work;
} audio_operation_t;

static void operation_release(claw_lua_guard_t *guard)
{
    audio_operation_t *op = (audio_operation_t *)guard;
    audio_decoder_delete(op->decoder); op->decoder = NULL;
    audio_file_encoder_delete(op->encoder); op->encoder = NULL;
    audio_input_delete(op->input); op->input = NULL;
    audio_output_delete(op->output); op->output = NULL;
    audio_analysis_delete(op->analysis); op->analysis = NULL;
    claw_lua_buffer_release(op->result); op->result = NULL;
    free(op->work); op->work = NULL;
    claw_lua_guard_detach(guard);
}

static int operation_close(lua_State *L)
{
    operation_release(&((audio_operation_t *)luaL_checkudata(L, 1, AUDIO_UTILS_OPERATION_META))->guard);
    return 0;
}

static audio_operation_t *operation_new(lua_State *L, size_t work_bytes)
{
    audio_operation_t *op = lua_newuserdata(L, sizeof(*op));
    memset(op, 0, sizeof(*op));
    luaL_setmetatable(L, AUDIO_UTILS_OPERATION_META);
    claw_lua_guard_attach(L, &op->guard, "audio.utils.operation", operation_release);
    op->work = audio_work_alloc(work_bytes);
    return op;
}

static int operation_error(lua_State *L, audio_operation_t *op, esp_err_t err, const char *fallback)
{
    operation_release(&op->guard);
    claw_lua_runtime_check_interrupt(L);
    return audio_error(L, err, fallback);
}

static uint64_t duration_frames(lua_State *L, int index, const audio_format_t *format)
{
    lua_Integer ms = luaL_checkinteger(L, index);
    luaL_argcheck(L, ms > 0 && ms <= AUDIO_MAX_DURATION_MS, index, "invalid audio duration");
    return (uint64_t)format->sample_rate * (uint32_t)ms / 1000;
}

int lua_audio_utils_play_tone(lua_State *L)
{
    lua_Number frequency = luaL_checknumber(L, 1);
    audio_format_t format = audio_parse_format(L, 3, false, false);
    luaL_argcheck(L, format.bits == 16 && isfinite(frequency) && frequency > 0 && frequency < format.sample_rate / 2.0, 1, "tone requires 16-bit PCM and a frequency below Nyquist");
    uint64_t frames = duration_frames(L, 2, &format);
    double gain = audio_option_number(L, 3, "gain", 0.5, 0, 1);
    int wave = audio_tone_wave(L, 3);
    size_t block = (size_t)format.sample_rate * AUDIO_PCM_BLOCK_MS / 1000;
    audio_operation_t *op = operation_new(L, block * format.bytes_per_frame);
    esp_err_t err = op->work ? audio_output_create(&format, 1, &op->output) : ESP_ERR_NO_MEM;
    double phase = 0;
    while (err == ESP_OK && frames) {
        if (claw_lua_runtime_stop_requested(L)) {
            return operation_error(L, op, ESP_ERR_TIMEOUT, "io_error");
        }
        size_t count = frames < block ? frames : block;
        phase = audio_tone_render((int16_t *)op->work, count, &format, frequency, gain, wave, phase);
        size_t offset = 0, bytes = count * format.bytes_per_frame;
        while (err == ESP_OK && offset < bytes) {
            size_t written = 0;
            err = audio_output_try_write(op->output, op->work + offset, bytes - offset, &written);
            offset += written;
            if (err == ESP_OK && offset < bytes) {
                claw_lua_wait_source_t source = audio_output_source(op->output, false);
                claw_lua_wait_one_try(L, &source, CLAW_LUA_WAIT_INFINITE);
            }
            if (claw_lua_runtime_stop_requested(L)) {
                return operation_error(L, op, ESP_ERR_TIMEOUT, "io_error");
            }
        }
        frames -= count;
    }
    if (err == ESP_OK) {
        err = audio_output_drain(L, op->output, AUDIO_FLUSH_TIMEOUT_MS);
    }
    if (err != ESP_OK) {
        return operation_error(L, op, err, "io_error");
    }
    operation_release(&op->guard);
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, ESP_OK, "io_error");
}

int lua_audio_utils_measure(lua_State *L)
{
    audio_format_t format = audio_parse_format(L, 2, true, false);
    uint64_t frames = duration_frames(L, 1, &format);
    audio_analysis_config_t config = audio_analysis_options(L, 2, &format);
    luaL_argcheck(L, frames >= (config.fft_size ? config.fft_size : config.hop_size), 1, "duration is shorter than the analysis window");
    uint32_t buffer_ms = audio_option_integer(L, 2, "buffer_ms", 0, 1, AUDIO_MAX_INPUT_BUFFER_MS);
    size_t block = (size_t)format.sample_rate * AUDIO_PCM_BLOCK_MS / 1000;
    audio_operation_t *op = operation_new(L, block * format.bytes_per_frame);
    esp_err_t err = op->work ? audio_analysis_create(&config, &op->analysis) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = audio_input_create(&format, buffer_ms, &op->input);
    }
    while (err == ESP_OK && frames) {
        size_t count = frames < block ? frames : block;
        size_t read = audio_input_read_wait(L, op->input, op->work, count * format.bytes_per_frame, CLAW_LUA_WAIT_INFINITE);
        if (claw_lua_runtime_stop_requested(L)) {
            return operation_error(L, op, ESP_ERR_TIMEOUT, "io_error");
        }
        if (!read) {
            err = audio_input_error(op->input);
            if (err == ESP_OK) {
                err = ESP_FAIL;
            }
            break;
        }
        bool updated;
        err = audio_analysis_push(op->analysis, op->work, read, &updated);
        frames -= read / format.bytes_per_frame;
    }
    if (err != ESP_OK) {
        return operation_error(L, op, err, "io_error");
    }
    audio_analysis_result(L, op->analysis);
    operation_release(&op->guard);
    claw_lua_runtime_check_interrupt(L);
    return 1;
}

int lua_audio_utils_decode(lua_State *L)
{
    const char *uri = audio_check_source(L, 1);
    audio_format_t format = audio_parse_format(L, 2, false, false);
    size_t maximum = audio_option_integer(L, 2, "max_bytes", AUDIO_DECODE_DEFAULT_MAX_BYTES, format.bytes_per_frame, INT32_MAX);
    size_t source_capacity = audio_option_integer(L, 2, "buffer_bytes", 8192, format.bytes_per_frame, AUDIO_MAX_IO_BYTES);
    size_t block = (size_t)format.sample_rate * AUDIO_PCM_BLOCK_MS / 1000 * format.bytes_per_frame;
    audio_operation_t *op = operation_new(L, block);
    if (!op->work) {
        return operation_error(L, op, ESP_ERR_NO_MEM, "no_memory");
    }
    op->result = claw_lua_buffer_new(L);
    esp_err_t err = audio_decoder_create(claw_lua_module_context(L, "audio"), uri, &format, source_capacity, &op->decoder);
    size_t total = 0;
    bool eof = false;
    while (err == ESP_OK && !eof) {
        size_t read = 0;
        err = audio_decoder_read_wait(L, op->decoder, op->work, block, CLAW_LUA_WAIT_INFINITE, &read, &eof);
        if (claw_lua_runtime_stop_requested(L)) {
            return operation_error(L, op, ESP_ERR_TIMEOUT, "decode_error");
        }
        if (err != ESP_OK) {
            break;
        }
        if (read > maximum - total) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        size_t capacity = claw_lua_buffer_capacity(op->result);
        if (total + read > capacity) {
            size_t next = capacity ? (capacity > maximum / 2 ? maximum : 2 * capacity) : (block < maximum ? block : maximum);
            if (next < total + read) {
                next = total + read;
            }
            err = claw_lua_buffer_resize(op->result, next);
            if (err != ESP_OK) {
                break;
            }
        }
        if (read) {
            memcpy((uint8_t *)claw_lua_buffer_data(op->result) + total, op->work, read);
        }
        total += read;
        if (claw_lua_runtime_stop_requested(L)) {
            return operation_error(L, op, ESP_ERR_TIMEOUT, "io_error");
        }
    }
    if (err != ESP_OK) {
        return operation_error(L, op, err, "decode_error");
    }
    /* The rooted result userdata becomes the caller's only owner after source teardown. */
    op->result = NULL;
    operation_release(&op->guard);
    claw_lua_runtime_check_interrupt(L);
    lua_pushinteger(L, total);
    return 2;
}

int lua_audio_utils_record(lua_State *L)
{
    const char *path = audio_check_file_path(L, 1, true);
    audio_format_t format = audio_parse_format(L, 3, true, false);
    uint64_t frames = duration_frames(L, 2, &format);
    audio_encoding_config_t config = audio_encoding_options(L, 3, audio_file_encoder_kind(L, 3, path), &format);
    uint32_t buffer_ms = audio_option_integer(L, 3, "buffer_ms", 0, 1, AUDIO_MAX_INPUT_BUFFER_MS);
    size_t block = (size_t)format.sample_rate * AUDIO_PCM_BLOCK_MS / 1000;
    audio_operation_t *op = operation_new(L, block * format.bytes_per_frame);
    esp_err_t err = op->work ? audio_input_create(&format, buffer_ms, &op->input) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = audio_file_encoder_create(path, &config, &op->encoder);
    }
    if (err == ESP_OK) {
        err = audio_input_flush(op->input);
    }
    while (err == ESP_OK && frames) {
        size_t count = frames < block ? frames : block;
        size_t read = audio_input_read_wait(L, op->input, op->work, count * format.bytes_per_frame, CLAW_LUA_WAIT_INFINITE);
        if (claw_lua_runtime_stop_requested(L)) {
            return operation_error(L, op, ESP_ERR_TIMEOUT, "io_error");
        }
        if (!read) {
            err = audio_input_error(op->input);
            if (err == ESP_OK) {
                err = ESP_FAIL;
            } break;
        }
        err = audio_file_encoder_write(op->encoder, op->work, read);
        frames -= read / format.bytes_per_frame;
    }
    if (err == ESP_OK) {
        err = audio_file_encoder_finish(op->encoder);
    }
    if (err != ESP_OK) {
        return operation_error(L, op, err, "io_error");
    }
    audio_file_encoder_info(L, op->encoder);
    operation_release(&op->guard);
    claw_lua_runtime_check_interrupt(L);
    return 1;
}

void audio_register_utils(lua_State *L)
{
    static const luaL_Reg operation_methods[] = {{NULL, NULL}};
    audio_create_meta(L, AUDIO_UTILS_OPERATION_META, operation_methods, operation_close, NULL);
    audio_register_player(L);
    static const luaL_Reg functions[] = {{"player", lua_audio_player_new}, {"play_tone", lua_audio_utils_play_tone}, {"measure", lua_audio_utils_measure}, {"decode", lua_audio_utils_decode}, {"record", lua_audio_utils_record}, {NULL, NULL}};
    luaL_newlib(L, functions);
    lua_setfield(L, -2, "utils");
}
