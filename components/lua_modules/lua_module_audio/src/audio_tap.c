/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"

esp_err_t audio_tap_init(audio_tap_t *tap, const audio_tap_ops_t *ops, const audio_format_t *format)
{
    if (!tap || !ops || !ops->push_locked || !ops->reset_locked || !ops->destroy || !format) {
        return ESP_ERR_INVALID_ARG;
    }
    audio_format_t completed = *format;
    esp_err_t err = audio_format_complete(&completed);
    if (err != ESP_OK) {
        return err;
    }
    tap->ops = ops;
    tap->format = completed;
    atomic_init(&tap->refs, 1);
    tap->attached = false;
    tap->lock = xSemaphoreCreateMutex();
    if (!tap->lock) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

audio_tap_t *audio_tap_retain(audio_tap_t *tap)
{
    if (tap) {
        atomic_fetch_add(&tap->refs, 1);
    }
    return tap;
}

void audio_tap_release(audio_tap_t *tap)
{
    if (!tap) {
        return;
    }
    if (atomic_fetch_sub(&tap->refs, 1) > 1) {
        return;
    }
    if (tap->lock) {
        vSemaphoreDelete(tap->lock);
        tap->lock = NULL;
    }
    tap->ops->destroy(tap);
}

const audio_format_t *audio_tap_format(const audio_tap_t *tap)
{
    return tap ? &tap->format : NULL;
}

audio_tap_t *audio_tap_check_arg(lua_State *L, int index)
{
    lua_audio_tap_t *u = luaL_testudata(L, index, AUDIO_METER_META);
    if (!u) {
        u = luaL_testudata(L, index, AUDIO_SPECTRUM_META);
    }
    luaL_argcheck(L, u != NULL, index, "audio.meter or audio.spectrum expected");
    luaL_argcheck(L, u->tap != NULL, index, "audio tap is closed");
    return u->tap;
}

audio_tap_t *audio_tap_check_self(lua_State *L, const char *meta)
{
    lua_audio_tap_t *u = luaL_checkudata(L, 1, meta);
    luaL_argcheck(L, u->tap != NULL, 1, "audio tap is closed");
    return u->tap;
}

esp_err_t audio_tap_attach(audio_tap_t *tap)
{
    if (!tap) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(tap->lock, portMAX_DELAY);
    if (tap->attached) {
        xSemaphoreGive(tap->lock);
        return ESP_ERR_INVALID_STATE;
    }
    tap->attached = true;
    atomic_fetch_add(&tap->refs, 1);
    xSemaphoreGive(tap->lock);
    return ESP_OK;
}

void audio_tap_detach(audio_tap_t *tap)
{
    if (!tap) {
        return;
    }
    xSemaphoreTake(tap->lock, portMAX_DELAY);
    tap->attached = false;
    xSemaphoreGive(tap->lock);
    audio_tap_release(tap);
}

esp_err_t audio_tap_push(audio_tap_t *tap, const void *pcm, size_t bytes, bool *updated)
{
    if (!tap || !updated || (!pcm && bytes) || bytes % tap->format.bytes_per_frame) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(tap->lock, portMAX_DELAY);
    esp_err_t err = tap->ops->push_locked(tap, pcm, bytes, updated);
    xSemaphoreGive(tap->lock);
    return err;
}

void audio_tap_reset(audio_tap_t *tap)
{
    if (!tap) {
        return;
    }
    xSemaphoreTake(tap->lock, portMAX_DELAY);
    tap->ops->reset_locked(tap);
    xSemaphoreGive(tap->lock);
}

void audio_tap_lua_release(claw_lua_guard_t *guard)
{
    lua_audio_tap_t *u = (lua_audio_tap_t *)guard;
    audio_tap_release(u->tap);
    u->tap = NULL;
    claw_lua_guard_detach(guard);
}

int audio_tap_push_lua(lua_State *L, const char *meta, int (*push_result)(lua_State *, audio_tap_t *))
{
    audio_tap_t *tap = audio_tap_check_self(L, meta);
    size_t bytes = 0;
    const uint8_t *pcm = audio_bytes(L, 2, 3, tap->format.bytes_per_frame, &bytes);
    luaL_argcheck(L, bytes <= AUDIO_MAX_IO_BYTES, 3, "analysis block is too large");
    bool updated = false;
    /* Reject manual pushes while a player owns the tap feed. */
    xSemaphoreTake(tap->lock, portMAX_DELAY);
    esp_err_t err = tap->attached ? ESP_ERR_INVALID_STATE : tap->ops->push_locked(tap, pcm, bytes, &updated);
    xSemaphoreGive(tap->lock);
    claw_lua_runtime_check_interrupt(L);
    if (err != ESP_OK) {
        return audio_error(L, err, "io_error");
    }
    if (!updated) {
        lua_pushboolean(L, false);
        return 1;
    }
    return push_result(L, tap);
}

int audio_tap_reset_lua(lua_State *L, const char *meta)
{
    audio_tap_reset(audio_tap_check_self(L, meta));
    return audio_ok(L, ESP_OK, "io_error");
}

int audio_tap_close_lua(lua_State *L, const char *meta)
{
    lua_audio_tap_t *u = luaL_checkudata(L, 1, meta);
    audio_tap_lua_release(&u->guard);
    return audio_ok(L, ESP_OK, "io_error");
}

float audio_tap_db(float value)
{
    return value > 0.000001f ? 20.0f * log10f(value) : AUDIO_TAP_SILENCE_DB;
}

double audio_tap_sample(const uint8_t *pcm, uint8_t bits)
{
    if (bits == 16) {
        int16_t sample;
        memcpy(&sample, pcm, sizeof(sample));
        return sample / 32768.0;
    }
    int32_t sample;
    memcpy(&sample, pcm, sizeof(sample));
    return sample / 2147483648.0;
}
