/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"

struct audio_output {
    audio_waiter_t waiter; /* First member is the bind/unbind context. */
    audio_mixer_track_handle_t track;
    void (*notify)(void *);
    void *notify_ctx;
    audio_format_t format;
    audio_format_t native;
    audio_converter_t converter;
    size_t block_bytes;
    size_t required;
    _Atomic esp_err_t error;
    bool wait_drain;
    bool reset;
    bool used;
    bool finished;
    bool ending;
    uint8_t *tail;
    uint32_t tail_bytes;
    uint32_t tail_offset;
};

typedef struct {
    claw_lua_guard_t guard;
    audio_output_handle_t output;
} lua_output_t;

static esp_err_t output_prepare(audio_output_handle_t output)
{
    esp_err_t err = audio_converter_create(&output->converter, &output->format, &output->native);
    if (err == ESP_OK) {
        err = audio_converter_prepare(&output->converter, output->block_bytes);
    }
    if (err != ESP_OK) {
        audio_converter_destroy(&output->converter);
    }
    output->reset = err != ESP_OK;
    return err;
}

esp_err_t audio_output_status(audio_output_handle_t output, audio_mixer_track_status_t *status)
{
    if (!output || !output->track || !status) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = audio_mixer_track_get_status(output->track, status);
    if (err == ESP_OK && output->error != ESP_OK) {
        status->last_error = output->error;
    }
    return err;
}

static bool output_ready(void *ctx)
{
    audio_output_handle_t output = ctx;
    audio_mixer_track_status_t status;
    if (audio_output_status(output, &status) != ESP_OK || status.last_error != ESP_OK) {
        return true;
    }
    return output->wait_drain ? !status.queued_bytes && !status.in_flight_bytes :
           status.capacity_bytes - status.queued_bytes >= output->required;
}

static const claw_lua_wait_ops_t s_output_wait = {
    .ready = output_ready, .bind = audio_waiter_bind, .unbind = audio_waiter_unbind,
};

claw_lua_wait_source_t audio_output_source(audio_output_handle_t output, bool drain)
{
    output->wait_drain = drain;
    return (claw_lua_wait_source_t) {
        .ops = &s_output_wait, .ctx = output
    };
}

static void output_space_notify(void *ctx)
{
    audio_output_handle_t output = ctx;
    audio_waiter_wake(&output->waiter);
    if (output->notify) {
        output->notify(output->notify_ctx);
    }
}

esp_err_t audio_output_set_notify(audio_output_handle_t output, void (*notify)(void *), void *ctx)
{
    if (!output || !output->track) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = audio_mixer_track_register_space_cb(output->track, NULL, NULL);
    if (err != ESP_OK) {
        return err;
    }
    output->notify = notify; output->notify_ctx = ctx;
    return audio_mixer_track_register_space_cb(output->track, output_space_notify, output);
}

esp_err_t audio_output_create(const audio_format_t *format, float gain, audio_output_handle_t *out)
{
    if (!audio_format_supported(format) || !out || !isfinite(gain) || gain < 0 || gain > 2) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    audio_mixer_handle_t mixer = NULL;
    audio_mixer_config_t config;
    if (audio_hub_get_mixer(&mixer) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = audio_mixer_get_config(mixer, &config);
    if (err != ESP_OK) {
        return err;
    }
    audio_output_handle_t output = calloc(1, sizeof(*output));
    if (!output) {
        return ESP_ERR_NO_MEM;
    }
    output->waiter = (audio_waiter_t)AUDIO_WAITER_INIT();
    output->format = *format;
    output->native = (audio_format_t) {
        .sample_rate = config.sample_rate, .channels = config.channels, .bits = config.bits
    };
    audio_format_complete(&output->native);
    output->block_bytes = (size_t)format->sample_rate * AUDIO_PCM_BLOCK_MS / 1000 * format->bytes_per_frame;
    const char *owner = claw_lua_current_owner_tag();
    err = audio_mixer_open_track(mixer, AUDIO_MIXER_TRACK_APP, owner ? owner : "audio/output", &output->track);
    if (err == ESP_ERR_INVALID_STATE) {
        err = CLAW_LUA_ERR_BUSY;
    }
    if (err == ESP_OK) {
        err = output_prepare(output);
    }
    if (err == ESP_OK) {
        output->required = output->converter.bypass ? output->block_bytes : output->converter.max_output_bytes;
        audio_mixer_track_status_t status;
        err = audio_output_status(output, &status);
        if (err == ESP_OK && output->required > status.capacity_bytes) {
            err = ESP_ERR_INVALID_SIZE;
        }
    }
    if (err == ESP_OK) {
        err = audio_mixer_track_set_gain(output->track, gain);
    }
    if (err == ESP_OK) {
        err = audio_mixer_track_register_space_cb(output->track, output_space_notify, output);
    }
    if (err != ESP_OK) {
        audio_output_delete(output);
        return err;
    }
    *out = output;
    return ESP_OK;
}

void audio_output_delete(audio_output_handle_t output)
{
    if (!output) {
        return;
    }
    if (output->track) {
        audio_mixer_close_track(output->track);
        output->track = NULL;
    }
    audio_converter_destroy(&output->converter);
    free(output); output = NULL;
}

esp_err_t audio_output_try_write(audio_output_handle_t output, const void *pcm, size_t bytes, size_t *written)
{
    if (!output || !written || (!pcm && bytes) || bytes % output->format.bytes_per_frame) {
        return ESP_ERR_INVALID_ARG;
    }
    *written = 0;
    if (!bytes) {
        return ESP_OK;
    }
    audio_mixer_track_status_t status;
    esp_err_t err = audio_output_status(output, &status);
    if (err != ESP_OK || status.last_error != ESP_OK) {
        return err != ESP_OK ? err : status.last_error;
    }
    if (output->ending && !output->finished) {
        return ESP_ERR_INVALID_STATE;
    }
    if (output->finished) {
        audio_converter_destroy(&output->converter);
        output->reset = true;
        output->finished = output->used = output->ending = false;
        output->tail = NULL; output->tail_bytes = output->tail_offset = 0;
    }
    if (output->reset) {
        err = output_prepare(output);
        if (err != ESP_OK) {
            output->error = err;
            return err;
        }
    }
    size_t count = bytes < output->block_bytes ? bytes : output->block_bytes;
    size_t room = status.capacity_bytes - status.queued_bytes;
    if (output->converter.bypass) {
        *written = audio_mixer_track_try_write(output->track, pcm, count);
        output->required = *written < count ? count - *written : count;
    } else {
        err = audio_converter_max_output(&output->converter, count, &output->required);
        if (err != ESP_OK) {
            output->error = err;
            return err;
        }
        if (room < output->required) {
            return ESP_OK;
        }
        uint8_t *converted = NULL;
        uint32_t converted_bytes = 0;
        err = audio_converter_process(&output->converter, pcm, count, &converted, &converted_bytes);
        if (err == ESP_OK && converted_bytes && audio_mixer_track_try_write(output->track, converted, converted_bytes) != converted_bytes) {
            err = ESP_FAIL;
        }
        if (err != ESP_OK) {
            output->error = err;
            return err;
        }
        *written = count;
    }
    if (*written) {
        output->used = true;
    }
    return ESP_OK;
}

esp_err_t audio_output_finish(audio_output_handle_t output)
{
    if (!output || !output->track) {
        return ESP_ERR_INVALID_ARG;
    }
    if (output->error != ESP_OK) {
        return output->error;
    }
    if (output->finished) {
        return ESP_OK;
    }
    if (!output->ending) {
        esp_err_t err = output->used && !output->reset ? audio_converter_finish(&output->converter, &output->tail, &output->tail_bytes) : ESP_OK;
        if (err != ESP_OK) {
            output->error = err;
            return err;
        }
        output->ending = true;
    }
    if (output->tail_offset < output->tail_bytes) {
        size_t left = output->tail_bytes - output->tail_offset;
        output->tail_offset += audio_mixer_track_try_write(output->track, output->tail + output->tail_offset, left);
        if (output->tail_offset < output->tail_bytes) {
            audio_mixer_track_status_t status;
            esp_err_t err = audio_output_status(output, &status);
            if (err != ESP_OK || status.last_error != ESP_OK) {
                return err != ESP_OK ? err : status.last_error;
            }
            size_t remaining = output->tail_bytes - output->tail_offset;
            output->required = remaining < output->native.bytes_per_frame ? remaining : output->native.bytes_per_frame;
            return ESP_ERR_TIMEOUT;
        }
    }
    output->finished = true;
    return ESP_OK;
}

esp_err_t audio_output_stop(audio_output_handle_t output)
{
    if (!output || !output->track) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = audio_mixer_track_stop(output->track);
    audio_converter_destroy(&output->converter);
    output->reset = true;
    output->used = output->finished = output->ending = false;
    output->tail = NULL; output->tail_bytes = output->tail_offset = 0;
    output->error = err;
    return err;
}

esp_err_t audio_output_set_gain(audio_output_handle_t output, float gain)
{
    return output ? audio_mixer_track_set_gain(output->track, gain) : ESP_ERR_INVALID_ARG;
}

const audio_format_t *audio_output_format(audio_output_handle_t output)
{
    return output ? &output->format : NULL;
}
const audio_format_t *audio_output_native_format(audio_output_handle_t output)
{
    return output ? &output->native : NULL;
}
size_t audio_output_block_bytes(audio_output_handle_t output)
{
    return output ? output->block_bytes : 0;
}

static lua_output_t *check_output(lua_State *L)
{
    lua_output_t *output = luaL_checkudata(L, 1, AUDIO_OUTPUT_META);
    luaL_argcheck(L, output->output != NULL, 1, "output is closed");
    return output;
}

static void output_release(claw_lua_guard_t *guard)
{
    lua_output_t *output = (lua_output_t *)guard;
    audio_output_delete(output->output);
    output->output = NULL;
    claw_lua_guard_detach(guard);
}

static int output_close(lua_State *L)
{
    output_release(&((lua_output_t *)luaL_checkudata(L, 1, AUDIO_OUTPUT_META))->guard);
    lua_pushboolean(L, true);
    return 1;
}

int lua_audio_output_new(lua_State *L)
{
    audio_format_t format = audio_parse_format(L, 1, false, true);
    float gain = audio_option_number(L, 1, "gain", 1, 0, 2);
    lua_output_t *output = lua_newuserdata(L, sizeof(*output));
    memset(output, 0, sizeof(*output));
    luaL_setmetatable(L, AUDIO_OUTPUT_META);
    claw_lua_guard_attach(L, &output->guard, "audio.output", output_release);
    esp_err_t err = audio_output_create(&format, gain, &output->output);
    return err == ESP_OK ? 1 : audio_error(L, err, "io_error");
}

static int output_write_all(lua_State *L, audio_output_handle_t output, const uint8_t *pcm, size_t bytes, uint32_t timeout)
{
    size_t total = 0;
    int64_t deadline = audio_deadline(timeout);
    esp_err_t err = ESP_OK;
    while (total < bytes) {
        if (total && deadline && esp_timer_get_time() >= deadline) {
            break;
        }
        size_t n = 0;
        err = audio_output_try_write(output, pcm + total, bytes - total, &n);
        total += n;
        if (err != ESP_OK || total == bytes || !timeout) {
            break;
        }
        claw_lua_wait_source_t source = audio_output_source(output, false);
        if (claw_lua_wait_any_until_try(L, &source, 1, deadline, NULL) != CLAW_LUA_WAIT_READY) {
            break;
        }
    }
    claw_lua_runtime_check_interrupt(L);
    if (err != ESP_OK && !total) {
        return audio_error(L, err, "io_error");
    }
    lua_pushinteger(L, total);
    return 1;
}

static int output_write_from(lua_State *L)
{
    audio_output_handle_t output = check_output(L)->output;
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_check(L, 2);
    size_t capacity = claw_lua_buffer_capacity(buffer);
    size_t frame = output->format.bytes_per_frame;
    lua_Integer offset = luaL_optinteger(L, 5, 0);
    luaL_argcheck(L, offset >= 0 && (size_t)offset <= capacity && offset % frame == 0, 5, "invalid PCM offset");
    size_t left = capacity - offset;
    lua_Integer bytes = luaL_optinteger(L, 3, left - left % frame);
    luaL_argcheck(L, bytes >= 0 && (size_t)bytes <= left && bytes % frame == 0, 3, "outside buffer or partial PCM frame");
    uint32_t timeout = audio_timeout(L, 4, CLAW_LUA_WAIT_INFINITE);
    const uint8_t *pcm = claw_lua_buffer_data(buffer);
    return output_write_all(L, output, pcm ? pcm + offset : NULL, bytes, timeout);
}

static int output_write_string(lua_State *L)
{
    audio_output_handle_t output = check_output(L)->output;
    size_t bytes;
    luaL_checktype(L, 2, LUA_TSTRING);
    const uint8_t *pcm = (const uint8_t *)lua_tolstring(L, 2, &bytes);
    luaL_argcheck(L, bytes % output->format.bytes_per_frame == 0, 2, "partial PCM frame");
    return output_write_all(L, output, pcm, bytes, audio_timeout(L, 3, CLAW_LUA_WAIT_INFINITE));
}

static int output_info(lua_State *L)
{
    audio_output_handle_t output = check_output(L)->output;
    lua_audio_push_format(L, &output->format);
    audio_set_bool(L, "opened", true);
    return 1;
}

static int output_status(lua_State *L)
{
    audio_output_handle_t output = check_output(L)->output;
    audio_mixer_track_status_t status;
    esp_err_t err = audio_output_status(output, &status);
    if (err != ESP_OK) {
        return audio_error(L, err, "io_error");
    }
    lua_newtable(L);
    audio_set_count(L, "queued_bytes", status.queued_bytes);
    audio_set_count(L, "capacity_bytes", status.capacity_bytes);
    audio_set_count(L, "in_flight_bytes", status.in_flight_bytes);
    audio_set_count(L, "pending_input_bytes", (size_t)output->converter.pending_frames * output->format.bytes_per_frame);
    audio_set_count(L, "pending_output_bytes", output->tail_bytes - output->tail_offset);
    audio_set_number(L, "queued_ms", ((double)status.queued_bytes + output->tail_bytes - output->tail_offset) * 1000 / output->native.bytes_per_frame / output->native.sample_rate + (double)output->converter.pending_frames * 1000 / output->format.sample_rate);
    audio_set_count(L, "consumed_frames", status.consumed_frames);
    audio_set_count(L, "missing_frames", status.missing_frames);
    lua_pushstring(L, esp_err_to_name(status.last_error)); lua_setfield(L, -2, "last_error");
    return 1;
}

static int output_gain(lua_State *L)
{
    audio_output_handle_t output = check_output(L)->output;
    lua_Number gain = luaL_checknumber(L, 2);
    luaL_argcheck(L, isfinite(gain) && gain >= 0 && gain <= 2, 2, "gain must be 0..2");
    return audio_ok(L, audio_output_set_gain(output, gain), "io_error");
}

static int output_stop(lua_State *L)
{
    return audio_ok(L, audio_output_stop(check_output(L)->output), "io_error");
}

esp_err_t audio_output_drain(lua_State *L, audio_output_handle_t output, uint32_t timeout)
{
    int64_t deadline = audio_deadline(timeout);
    esp_err_t err;
    do {
        err = audio_output_finish(output);
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            break;
        }
        audio_mixer_track_status_t status;
        esp_err_t checked = audio_output_status(output, &status);
        if (checked != ESP_OK || status.last_error != ESP_OK) {
            err = checked != ESP_OK ? checked : status.last_error;
            break;
        }
        if (err == ESP_OK && !status.queued_bytes && !status.in_flight_bytes) {
            break;
        }
        claw_lua_wait_source_t source = audio_output_source(output, err == ESP_OK);
        if (!timeout || claw_lua_wait_any_until_try(L, &source, 1, deadline, NULL) != CLAW_LUA_WAIT_READY) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
    } while (true);
    return err;
}

static int output_flush(lua_State *L)
{
    audio_output_handle_t output = check_output(L)->output;
    esp_err_t err = audio_output_drain(L, output, audio_timeout(L, 2, AUDIO_FLUSH_TIMEOUT_MS));
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "io_error");
}

static bool output_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_output_t *output = luaL_testudata(L, index, AUDIO_OUTPUT_META);
    if (!output) {
        return false;
    }
    if (!output->output) {
        *out = (claw_lua_wait_source_t) {
            .ops = &audio_closed_wait
        };
        return true;
    }
    output->output->required = output->output->converter.bypass ? output->output->block_bytes : output->output->converter.max_output_bytes;
    *out = audio_output_source(output->output, false);
    return true;
}

void audio_register_output(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"write", output_write_string}, {"write_from", output_write_from}, {"flush", output_flush},
        {"stop", output_stop}, {"set_gain", output_gain}, {"info", output_info}, {"status", output_status}, {"close", output_close}, {NULL, NULL},
    };
    static const claw_lua_wait_adapter_t wait = {.get_source = output_get_source};
    audio_create_meta(L, AUDIO_OUTPUT_META, methods, output_close, &wait);
}
