/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"

#define AUDIO_PCM_INTERRUPT_SAMPLES 1024

static int16_t pcm_load(const uint8_t *at)
{
    int16_t sample;
    memcpy(&sample, at, sizeof(sample));
    return sample;
}

static void pcm_store(uint8_t *at, double value)
{
    int16_t sample = value >= INT16_MAX ? INT16_MAX : value <= INT16_MIN ? INT16_MIN : (int16_t)value;
    memcpy(at, &sample, sizeof(sample));
}

int lua_audio_pcm_gain(lua_State *L)
{
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_check(L, 1);
    size_t bytes;
    audio_bytes(L, 1, 2, sizeof(int16_t), &bytes);
    lua_Number gain = luaL_checknumber(L, 3);
    lua_Number end = luaL_optnumber(L, 4, gain);
    luaL_argcheck(L, isfinite(gain) && gain >= 0 && gain <= 8, 3, "gain must be 0..8");
    luaL_argcheck(L, isfinite(end) && end >= 0 && end <= 8, 4, "gain must be 0..8");
    uint8_t *pcm = claw_lua_buffer_data(buffer);
    size_t samples = bytes / sizeof(int16_t);
    for (size_t i = 0; i < samples; ++i) {
        if (i % AUDIO_PCM_INTERRUPT_SAMPLES == 0) {
            claw_lua_runtime_check_interrupt(L);
        }
        double scale = samples > 1 ? gain + (end - gain) * i / (samples - 1) : end;
        pcm_store(pcm + i * sizeof(int16_t), pcm_load(pcm + i * sizeof(int16_t)) * scale);
    }
    return audio_ok(L, ESP_OK, "io_error");
}

int lua_audio_pcm_mix(lua_State *L)
{
    claw_lua_buffer_handle_t dst = claw_lua_buffer_check(L, 1);
    size_t bytes;
    const uint8_t *src = audio_bytes(L, 2, 3, sizeof(int16_t), &bytes);
    luaL_argcheck(L, bytes <= claw_lua_buffer_capacity(dst), 3, "outside destination buffer");
    lua_Number gain = luaL_optnumber(L, 4, 1);
    luaL_argcheck(L, isfinite(gain) && gain >= 0 && gain <= 8, 4, "gain must be 0..8");
    uint8_t *pcm = claw_lua_buffer_data(dst);
    for (size_t i = 0; i < bytes; i += sizeof(int16_t)) {
        if (i % (AUDIO_PCM_INTERRUPT_SAMPLES * sizeof(int16_t)) == 0) {
            claw_lua_runtime_check_interrupt(L);
        }
        pcm_store(pcm + i, pcm_load(pcm + i) + (double)pcm_load(src + i) * gain);
    }
    return audio_ok(L, ESP_OK, "io_error");
}

/* Phase is normalized to [0, 1); noise carries its PRNG state in that fraction. */
static double audio_tone_render(int16_t *pcm, size_t frames, const audio_format_t *format, double frequency, double gain, int wave, double phase)
{
    uint32_t noise = (uint32_t)(phase * 4294967296.0);
    double step = frequency / format->sample_rate;
    for (size_t i = 0; i < frames; ++i) {
        double sample;
        switch (wave) {
        case 1: sample = phase < 0.5 ? 1 : -1; break;
        case 2: sample = 1 - 4 * fabs(phase - 0.5); break;
        case 3:
            noise = noise * UINT32_C(1664525) + UINT32_C(1013904223);
            sample = (double)noise / 2147483648.0 - 1;
            break;
        default: sample = sin(2 * M_PI * phase); break;
        }
        int16_t value = (int16_t)(sample * gain * INT16_MAX);
        for (size_t ch = 0; ch < format->channels; ++ch) {
            memcpy((uint8_t *)pcm + (i * format->channels + ch) * sizeof(value), &value, sizeof(value));
        }
        phase += step;
        phase -= floor(phase);
    }
    return wave == 3 ? (double)noise / 4294967296.0 : phase;
}

static int audio_tone_wave(lua_State *L, int index)
{
    if (lua_isnoneornil(L, index)) {
        return 0;
    }
    luaL_checktype(L, index, LUA_TTABLE);
    lua_getfield(L, index, "wave");
    static const char *const waves[] = {"sine", "square", "triangle", "noise", NULL};
    int wave = luaL_checkoption(L, -1, "sine", waves);
    lua_pop(L, 1);
    return wave;
}

int lua_audio_pcm_tone(lua_State *L)
{
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_check(L, 1);
    luaL_checktype(L, 3, LUA_TTABLE);
    audio_format_t format = audio_parse_format(L, 3, false, false);
    luaL_argcheck(L, format.bits == 16, 3, "tone requires 16-bit PCM");
    size_t bytes;
    audio_bytes(L, 1, 2, format.bytes_per_frame, &bytes);
    lua_getfield(L, 3, "freq_hz");
    lua_Number frequency = luaL_checknumber(L, -1);
    lua_pop(L, 1);
    luaL_argcheck(L, isfinite(frequency) && frequency > 0 && frequency < format.sample_rate / 2.0, 3, "frequency must be below Nyquist");
    double gain = audio_option_number(L, 3, "gain", 0.5, 0, 1);
    lua_getfield(L, 3, "phase");
    double phase = luaL_optnumber(L, -1, 0);
    lua_pop(L, 1);
    luaL_argcheck(L, isfinite(phase) && phase >= 0 && phase < 1, 3, "phase must be in [0, 1)");
    int wave = audio_tone_wave(L, 3);
    size_t frames = bytes / format.bytes_per_frame;
    size_t block = (size_t)format.sample_rate * AUDIO_PCM_BLOCK_MS / 1000;
    for (size_t i = 0; i < frames; i += block) {
        claw_lua_runtime_check_interrupt(L);
        size_t count = frames - i < block ? frames - i : block;
        phase = audio_tone_render((int16_t *)claw_lua_buffer_data(buffer) + i * format.channels, count, &format, frequency, gain, wave, phase);
    }
    // Float32 rounding can reach 1 even though the internal double is below it.
    lua_Number next_phase = (lua_Number)phase;
    lua_pushnumber(L, next_phase >= 1 ? 0 : next_phase);
    return 1;
}

void audio_register_pcm(lua_State *L)
{
    static const luaL_Reg methods[] = {{"gain", lua_audio_pcm_gain}, {"mix", lua_audio_pcm_mix}, {"tone", lua_audio_pcm_tone}, {NULL, NULL}};
    luaL_newlib(L, methods);
    lua_setfield(L, -2, "pcm");
}
