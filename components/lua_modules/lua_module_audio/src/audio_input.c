/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"

struct audio_input {
    audio_waiter_t waiter; /* First member is the bind/unbind context. */
    audio_capture_sub_handle_t sub;
    audio_format_t format;
    float gain;
    uint32_t buffer_ms;
};

typedef struct {
    claw_lua_guard_t guard;
    audio_input_handle_t input;
} lua_input_t;

static bool input_ready(void *ctx)
{
    audio_input_handle_t input = ctx;
    return !input->sub || audio_capture_sub_available(input->sub) >= input->format.bytes_per_frame || audio_input_error(input) != ESP_OK;
}

static const claw_lua_wait_ops_t s_input_wait = {
    .ready = input_ready, .bind = audio_waiter_bind, .unbind = audio_waiter_unbind,
};

claw_lua_wait_source_t audio_input_source(audio_input_handle_t input)
{
    return (claw_lua_wait_source_t) {
        .ops = &s_input_wait, .ctx = input
    };
}

esp_err_t audio_input_create(const audio_format_t *format, uint32_t buffer_ms, audio_input_handle_t *out)
{
    if (!audio_format_supported(format) || !out || buffer_ms > AUDIO_MAX_INPUT_BUFFER_MS) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    audio_capture_handle_t capture = NULL;
    audio_capture_config_t config;
    if (audio_hub_get_capture(&capture) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = audio_capture_get_config(capture, &config);
    if (err != ESP_OK) {
        return err;
    }
    audio_input_handle_t input = calloc(1, sizeof(*input));
    if (!input) {
        return ESP_ERR_NO_MEM;
    }
    input->waiter = (audio_waiter_t)AUDIO_WAITER_INIT();
    input->format = *format;
    input->gain = 1;
    audio_capture_sub_format_t requested = {
        .sample_rate = format->sample_rate, .channels = format->channels, .bits = format->bits,
        .ring_frames = buffer_ms ? (buffer_ms + config.frame_ms - 1) / config.frame_ms : 0,
    };
    input->buffer_ms = (requested.ring_frames ? requested.ring_frames : config.ring_frames) * config.frame_ms;
    const char *owner = claw_lua_current_owner_tag();
    err = audio_capture_open_subscriber(capture, AUDIO_CAPTURE_SUB_APP, &requested, owner ? owner : "audio/input", &input->sub);
    if (err == ESP_ERR_INVALID_STATE) {
        err = CLAW_LUA_ERR_BUSY;
    }
    if (err == ESP_OK) {
        err = audio_capture_sub_register_ready_cb(input->sub, audio_waiter_wake, &input->waiter);
    }
    if (err != ESP_OK) {
        audio_input_delete(input);
        return err;
    }
    *out = input;
    return ESP_OK;
}

void audio_input_delete(audio_input_handle_t input)
{
    if (!input) {
        return;
    }
    if (input->sub) {
        audio_capture_close_subscriber(input->sub);
        input->sub = NULL;
    }
    free(input); input = NULL;
}

size_t audio_input_read(audio_input_handle_t input, void *pcm, size_t bytes)
{
    if (!input || !input->sub || !pcm || bytes % input->format.bytes_per_frame) {
        return 0;
    }
    size_t block = (size_t)input->format.sample_rate * AUDIO_PCM_BLOCK_MS / 1000 * input->format.bytes_per_frame;
    size_t n = audio_capture_sub_read(input->sub, pcm, bytes < block ? bytes : block, 0);
    audio_apply_gain(pcm, n, input->format.bits, input->gain);
    return n;
}

esp_err_t audio_input_flush(audio_input_handle_t input)
{
    return input && input->sub ? audio_capture_sub_flush(input->sub) : ESP_ERR_INVALID_STATE;
}

void audio_input_set_gain(audio_input_handle_t input, float gain)
{
    if (input && isfinite(gain) && gain >= 0 && gain <= 8) {
        input->gain = gain;
    }
}

const audio_format_t *audio_input_format(audio_input_handle_t input)
{
    return input ? &input->format : NULL;
}

esp_err_t audio_input_status(audio_input_handle_t input, size_t *available, uint64_t *dropped)
{
    if (!input || !input->sub || !available || !dropped) {
        return ESP_ERR_INVALID_ARG;
    }
    *available = audio_capture_sub_available(input->sub);
    return audio_capture_sub_get_dropped_bytes(input->sub, dropped);
}

esp_err_t audio_input_error(audio_input_handle_t input)
{
    if (!input || !input->sub) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t error;
    esp_err_t err = audio_capture_sub_get_error(input->sub, &error);
    return err == ESP_OK ? error : err;
}

static lua_input_t *check_input(lua_State *L)
{
    lua_input_t *input = luaL_checkudata(L, 1, AUDIO_INPUT_META);
    luaL_argcheck(L, input->input != NULL, 1, "input is closed");
    return input;
}

static void input_release(claw_lua_guard_t *guard)
{
    lua_input_t *input = (lua_input_t *)guard;
    audio_input_delete(input->input);
    input->input = NULL;
    claw_lua_guard_detach(guard);
}

static int input_close(lua_State *L)
{
    lua_input_t *input = luaL_checkudata(L, 1, AUDIO_INPUT_META);
    input_release(&input->guard);
    lua_pushboolean(L, true);
    return 1;
}

int lua_audio_input_new(lua_State *L)
{
    audio_format_t format = audio_parse_format(L, 1, true, true);
    uint32_t buffer_ms = audio_option_integer(L, 1, "buffer_ms", 0, 1, AUDIO_MAX_INPUT_BUFFER_MS);
    lua_input_t *input = lua_newuserdata(L, sizeof(*input));
    memset(input, 0, sizeof(*input));
    luaL_setmetatable(L, AUDIO_INPUT_META);
    claw_lua_guard_attach(L, &input->guard, "audio.input", input_release);
    esp_err_t err = audio_input_create(&format, buffer_ms, &input->input);
    return err == ESP_OK ? 1 : audio_error(L, err, "io_error");
}

size_t audio_input_read_wait(lua_State *L, audio_input_handle_t input, void *pcm, size_t bytes, uint32_t timeout)
{
    int64_t deadline = audio_deadline(timeout);
    claw_lua_wait_source_t source = audio_input_source(input);
    size_t got;
    while (!(got = audio_input_read(input, pcm, bytes)) && timeout && audio_input_error(input) == ESP_OK) {
        if (claw_lua_wait_any_until_try(L, &source, 1, deadline, NULL) != CLAW_LUA_WAIT_READY) {
            break;
        }
    }
    return got;
}

static int input_read_into(lua_State *L)
{
    audio_input_handle_t input = check_input(L)->input;
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_check(L, 2);
    size_t frame = input->format.bytes_per_frame;
    size_t capacity = claw_lua_buffer_capacity(buffer);
    lua_Integer bytes = luaL_optinteger(L, 3, capacity - capacity % frame);
    luaL_argcheck(L, bytes > 0 && (size_t)bytes <= capacity && (size_t)bytes % frame == 0, 3, "outside buffer or partial PCM frame");
    uint32_t timeout = audio_timeout(L, 4, CLAW_LUA_WAIT_INFINITE);
    size_t got = audio_input_read_wait(L, input, claw_lua_buffer_data(buffer), (size_t)bytes, timeout);
    claw_lua_runtime_check_interrupt(L);
    if (!got && audio_input_error(input) != ESP_OK) {
        return audio_error(L, audio_input_error(input), "io_error");
    }
    lua_pushinteger(L, got);
    return 1;
}

static int input_read_string(lua_State *L)
{
    audio_input_handle_t input = check_input(L)->input;
    lua_Integer bytes = luaL_checkinteger(L, 2);
    luaL_argcheck(L, bytes > 0 && bytes <= AUDIO_MAX_IO_BYTES && bytes % input->format.bytes_per_frame == 0, 2, "invalid PCM byte count");
    uint32_t timeout = audio_timeout(L, 3, CLAW_LUA_WAIT_INFINITE);
    /* The temporary userdata remains rooted if allocation or cancellation raises. */
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    esp_err_t err = claw_lua_buffer_resize(buffer, bytes);
    if (err != ESP_OK) {
        return audio_error(L, err, "no_memory");
    }
    size_t got = audio_input_read_wait(L, input, claw_lua_buffer_data(buffer), bytes, timeout);
    if (claw_lua_runtime_stop_requested(L)) {
        claw_lua_buffer_release(buffer);
        claw_lua_runtime_check_interrupt(L);
    }
    if (!got && audio_input_error(input) != ESP_OK) {
        claw_lua_buffer_release(buffer);
        return audio_error(L, audio_input_error(input), "io_error");
    }
    lua_pushlstring(L, claw_lua_buffer_data(buffer), got);
    claw_lua_buffer_release(buffer);
    return 1;
}

static int input_info(lua_State *L)
{
    audio_format_t format = check_input(L)->input->format;
    lua_audio_push_format(L, &format);
    audio_set_number(L, "buffer_ms", check_input(L)->input->buffer_ms);
    audio_set_bool(L, "opened", true);
    return 1;
}

static int input_status(lua_State *L)
{
    audio_input_handle_t input = check_input(L)->input;
    size_t available;
    uint64_t dropped;
    esp_err_t err = audio_input_status(input, &available, &dropped);
    if (err != ESP_OK) {
        return audio_error(L, err, "io_error");
    }
    lua_newtable(L);
    audio_set_count(L, "available_bytes", available);
    audio_set_count(L, "dropped_bytes", dropped);
    lua_pushstring(L, esp_err_to_name(audio_input_error(input))); lua_setfield(L, -2, "last_error");
    return 1;
}

static int input_gain(lua_State *L)
{
    audio_input_handle_t input = check_input(L)->input;
    lua_Number gain = luaL_checknumber(L, 2);
    luaL_argcheck(L, isfinite(gain) && gain >= 0 && gain <= 8, 2, "gain must be 0..8");
    audio_input_set_gain(input, gain);
    return audio_ok(L, ESP_OK, "io_error");
}

static int input_flush(lua_State *L)
{
    return audio_ok(L, audio_input_flush(check_input(L)->input), "io_error");
}

static bool input_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_input_t *input = luaL_testudata(L, index, AUDIO_INPUT_META);
    if (!input) {
        return false;
    }
    if (!input->input) {
        *out = (claw_lua_wait_source_t) {
            .ops = &audio_closed_wait
        };
        return true;
    }
    *out = audio_input_source(input->input);
    return true;
}

void audio_register_input(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"read_into", input_read_into}, {"read", input_read_string}, {"set_gain", input_gain},
        {"flush", input_flush}, {"info", input_info}, {"status", input_status}, {"close", input_close}, {NULL, NULL},
    };
    static const claw_lua_wait_adapter_t wait = {.get_source = input_get_source};
    audio_create_meta(L, AUDIO_INPUT_META, methods, input_close, &wait);
}
