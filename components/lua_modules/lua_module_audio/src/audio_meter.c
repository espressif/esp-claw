/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"

typedef struct {
    audio_tap_t tap;
    uint32_t window_size;
    uint32_t hop_size;
    uint32_t position;
    uint32_t filled;
    uint32_t since_result;
    float *raw;
    float rms;
    float peak;
    bool has_result;
} audio_meter_t;

static void meter_destroy(audio_tap_t *tap)
{
    audio_meter_t *m = (audio_meter_t *)tap;
    free(m->raw);
    m->raw = NULL;
    free(m);
}

static void meter_reset_locked(audio_tap_t *tap)
{
    audio_meter_t *m = (audio_meter_t *)tap;
    m->position = m->filled = m->since_result = 0;
    m->rms = m->peak = 0;
    m->has_result = false;
    if (m->raw) {
        memset(m->raw, 0, (size_t)m->window_size * sizeof(float));
    }
}

static void meter_compute(audio_meter_t *m)
{
    double sum = 0;
    float peak = 0;
    for (uint32_t i = 0; i < m->window_size; ++i) {
        float value = m->raw[i];
        sum += (double)value * value;
        peak = fmaxf(peak, fabsf(value));
    }
    m->rms = (float)sqrt(sum / m->window_size);
    m->peak = peak;
    m->has_result = true;
}

static esp_err_t meter_push_locked(audio_tap_t *tap, const void *pcm, size_t bytes, bool *updated)
{
    audio_meter_t *m = (audio_meter_t *)tap;
    *updated = false;
    const uint8_t *data = pcm;
    size_t sample_bytes = m->tap.format.bits / 8;
    size_t frames = bytes / m->tap.format.bytes_per_frame;
    for (size_t i = 0; i < frames; ++i) {
        double mono = 0;
        for (uint32_t ch = 0; ch < m->tap.format.channels; ++ch) {
            mono += audio_tap_sample(data + i * m->tap.format.bytes_per_frame + ch * sample_bytes, m->tap.format.bits);
        }
        mono /= m->tap.format.channels;
        m->raw[m->position] = (float)mono;
        m->position = (m->position + 1) % m->window_size;
        if (m->filled < m->window_size) {
            m->filled++;
        }
    }
    if (frames > UINT32_MAX - m->since_result) {
        m->since_result = m->hop_size + (uint32_t)(frames % m->hop_size);
    } else {
        m->since_result += (uint32_t)frames;
    }
    if (m->filled == m->window_size && m->since_result >= m->hop_size) {
        meter_compute(m);
        m->since_result %= m->hop_size;
        *updated = true;
    }
    return ESP_OK;
}

static const audio_tap_ops_t s_meter_ops = {
    .push_locked = meter_push_locked,
    .reset_locked = meter_reset_locked,
    .destroy = meter_destroy,
};

static esp_err_t meter_create(const audio_format_t *format, uint32_t window_size, uint32_t hop_size, audio_tap_t **out)
{
    if (!format || !window_size || window_size > format->sample_rate || !hop_size || hop_size > window_size) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    audio_meter_t *m = calloc(1, sizeof(*m));
    if (!m) {
        return ESP_ERR_NO_MEM;
    }
    m->window_size = window_size;
    m->hop_size = hop_size;
    esp_err_t err = audio_tap_init(&m->tap, &s_meter_ops, format);
    if (err != ESP_OK) {
        free(m);
        return err;
    }
    m->raw = audio_work_alloc((size_t)window_size * sizeof(float));
    if (!m->raw) {
        audio_tap_release(&m->tap);
        return ESP_ERR_NO_MEM;
    }
    memset(m->raw, 0, (size_t)window_size * sizeof(float));
    *out = &m->tap;
    return ESP_OK;
}

static int meter_result(lua_State *L, audio_tap_t *tap)
{
    audio_meter_t *m = (audio_meter_t *)tap;
    xSemaphoreTake(tap->lock, portMAX_DELAY);
    bool has_result = m->has_result;
    float rms = m->rms;
    float peak = m->peak;
    xSemaphoreGive(tap->lock);
    if (!has_result) {
        lua_pushboolean(L, false);
        return 1;
    }
    lua_newtable(L);
    audio_set_number(L, "rms", rms);
    audio_set_number(L, "rms_db", audio_tap_db(rms));
    audio_set_number(L, "peak", peak);
    audio_set_number(L, "peak_db", audio_tap_db(peak));
    return 1;
}

int lua_audio_meter_new(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "sample_rate");
    luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    audio_format_t format = audio_parse_format(L, 1, false, false);
    uint32_t window_size = audio_option_integer(L, 1, "window_size", format.sample_rate / 50, 1, format.sample_rate);
    uint32_t hop_size = audio_option_integer(L, 1, "hop_size", window_size, 1, window_size);
    lua_audio_tap_t *u = lua_newuserdata(L, sizeof(*u));
    memset(u, 0, sizeof(*u));
    luaL_setmetatable(L, AUDIO_METER_META);
    claw_lua_guard_attach(L, &u->guard, "audio.meter", audio_tap_lua_release);
    esp_err_t err = meter_create(&format, window_size, hop_size, &u->tap);
    if (err == ESP_ERR_INVALID_ARG) {
        return luaL_error(L, "invalid meter configuration");
    }
    return err == ESP_OK ? 1 : audio_error(L, err, "io_error");
}

static int meter_push(lua_State *L)
{
    return audio_tap_push_lua(L, AUDIO_METER_META, meter_result);
}

static int meter_last(lua_State *L)
{
    return meter_result(L, audio_tap_check_self(L, AUDIO_METER_META));
}

static int meter_info(lua_State *L)
{
    audio_meter_t *m = (audio_meter_t *)audio_tap_check_self(L, AUDIO_METER_META);
    lua_audio_push_format(L, &m->tap.format);
    audio_set_number(L, "window_size", m->window_size);
    audio_set_number(L, "hop_size", m->hop_size);
    return 1;
}

static int meter_reset(lua_State *L)
{
    return audio_tap_reset_lua(L, AUDIO_METER_META);
}

static int meter_close(lua_State *L)
{
    return audio_tap_close_lua(L, AUDIO_METER_META);
}

void audio_register_meter(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"push", meter_push}, {"last", meter_last}, {"info", meter_info}, {"reset", meter_reset}, {"close", meter_close}, {NULL, NULL}
    };
    audio_create_meta(L, AUDIO_METER_META, methods, meter_close, NULL);
}
