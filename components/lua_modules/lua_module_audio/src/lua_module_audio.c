/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_audio.h"
#include "audio_core.h"
#include "audio_encoding.h"
#include "audio_writer.h"
#include "sdkconfig.h"

static int audio_info(lua_State *L)
{
    bool output_ready = false, input_ready = false;
    lua_newtable(L);
    size_t track_total = 0, track_used = 0, input_total = 0, input_used = 0;
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    audio_mixer_handle_t mixer = NULL;
    audio_capture_handle_t capture = NULL;
    audio_mixer_config_t output;
    audio_capture_config_t input;
    if (audio_hub_get_mixer(&mixer) == ESP_OK && audio_mixer_get_config(mixer, &output) == ESP_OK) {
        audio_format_t format = {.sample_rate = output.sample_rate, .channels = output.channels, .bits = output.bits};
        audio_format_complete(&format);
        lua_audio_push_format(L, &format); lua_setfield(L, -2, "output");
        output_ready = true;
        audio_mixer_get_app_track_usage(mixer, &track_total, &track_used);
    }
    if (audio_hub_get_capture(&capture) == ESP_OK && audio_capture_get_config(capture, &input) == ESP_OK) {
        audio_format_t format = {.sample_rate = input.sample_rate, .channels = input.channels, .bits = input.bits};
        audio_format_complete(&format);
        lua_audio_push_format(L, &format); lua_setfield(L, -2, "input");
        input_ready = true;
        audio_capture_get_app_sub_usage(capture, &input_total, &input_used);
    }
#endif
    lua_newtable(L); audio_set_number(L, "total", track_total); audio_set_number(L, "free", track_total - track_used); lua_setfield(L, -2, "tracks");
    lua_newtable(L); audio_set_number(L, "total", input_total); audio_set_number(L, "free", input_total - input_used); lua_setfield(L, -2, "inputs");
    size_t decoder_total = 0, decoder_used = 0;
    audio_service_get_usage(claw_lua_module_context(L, "audio"), &decoder_total, &decoder_used);
    lua_newtable(L); audio_set_number(L, "total", decoder_total); audio_set_number(L, "free", decoder_total - decoder_used); lua_setfield(L, -2, "decoders");
    lua_newtable(L);
    audio_set_bool(L, "input", input_ready);
    audio_set_bool(L, "output", output_ready);
    audio_set_bool(L, "pcm", true);
    audio_set_bool(L, "converter", true);
    audio_set_bool(L, "meter", true);
    audio_set_bool(L, "spectrum", true);
    audio_set_bool(L, "decoder", true);
#if CONFIG_AUDIO_DECODER_AAC_SUPPORT || CONFIG_AUDIO_DECODER_OPUS_SUPPORT || CONFIG_AUDIO_DECODER_PCM_SUPPORT || CONFIG_AUDIO_DECODER_G711_SUPPORT || CONFIG_AUDIO_DECODER_MP3_SUPPORT
    audio_set_bool(L, "decoder", true);
#else
    audio_set_bool(L, "decoder", false);
#endif
    lua_newtable(L);
#if CONFIG_AUDIO_DECODER_AAC_SUPPORT
    lua_pushliteral(L, "aac"); lua_rawseti(L, -2, lua_rawlen(L, -2) + 1);
#endif
#if CONFIG_AUDIO_DECODER_OPUS_SUPPORT
    lua_pushliteral(L, "opus"); lua_rawseti(L, -2, lua_rawlen(L, -2) + 1);
#endif
#if CONFIG_AUDIO_DECODER_PCM_SUPPORT
    lua_pushliteral(L, "pcm"); lua_rawseti(L, -2, lua_rawlen(L, -2) + 1);
#endif
#if CONFIG_AUDIO_DECODER_G711_SUPPORT
    lua_pushliteral(L, "g711a"); lua_rawseti(L, -2, lua_rawlen(L, -2) + 1);
    lua_pushliteral(L, "g711u"); lua_rawseti(L, -2, lua_rawlen(L, -2) + 1);
#endif
#if CONFIG_AUDIO_DECODER_MP3_SUPPORT
    lua_pushliteral(L, "mp3"); lua_rawseti(L, -2, lua_rawlen(L, -2) + 1);
#endif
    lua_setfield(L, -2, "decoder_formats");
    audio_set_bool(L, "reader", true);
    audio_set_bool(L, "writer", true);
    audio_set_bool(L, "player", output_ready);
    audio_set_bool(L, "sampler", output_ready);
#if CONFIG_AUDIO_ENCODER_AAC_SUPPORT || CONFIG_AUDIO_ENCODER_OPUS_SUPPORT
    audio_set_bool(L, "encoder", true);
#else
    audio_set_bool(L, "encoder", false);
#endif
    lua_newtable(L);
#if CONFIG_AUDIO_ENCODER_AAC_SUPPORT
    lua_pushliteral(L, "aac"); lua_rawseti(L, -2, lua_rawlen(L, -2) + 1);
#endif
#if CONFIG_AUDIO_ENCODER_OPUS_SUPPORT
    lua_pushliteral(L, "opus"); lua_rawseti(L, -2, lua_rawlen(L, -2) + 1);
#endif
    lua_setfield(L, -2, "encoder_formats");
    lua_setfield(L, -2, "capabilities");
    return 1;
}

static int audio_output_volume(lua_State *L)
{
    bool set = !lua_isnoneornil(L, 1);
    lua_Integer volume = set ? luaL_checkinteger(L, 1) : 0;
    luaL_argcheck(L, !set || (volume >= 0 && volume <= 100), 1, "volume must be 0..100");
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    audio_mixer_handle_t mixer = NULL;
    if (audio_hub_get_mixer(&mixer) == ESP_OK) {
        if (set) {
            return audio_ok(L, audio_mixer_set_output_volume(mixer, volume), "io_error");
        }
        int current = 0;
        esp_err_t err = audio_mixer_get_output_volume(mixer, &current);
        if (err != ESP_OK) {
            return audio_error(L, err, "io_error");
        }
        lua_pushinteger(L, current);
        return 1;
    }
#endif
    return audio_error(L, ESP_ERR_NOT_FOUND, "not_available");
}

static int audio_input_gain(lua_State *L)
{
    bool set = !lua_isnoneornil(L, 1);
    lua_Number gain = set ? luaL_checknumber(L, 1) : 0;
    luaL_argcheck(L, !set || (isfinite(gain) && gain >= 0 && gain <= AUDIO_CAPTURE_INPUT_GAIN_DB_MAX), 1, "invalid input gain");
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    audio_capture_handle_t capture = NULL;
    if (audio_hub_get_capture(&capture) == ESP_OK) {
        if (set) {
            return audio_ok(L, audio_capture_set_input_gain(capture, gain), "io_error");
        }
        float current = 0;
        esp_err_t err = audio_capture_get_input_gain(capture, &current);
        if (err != ESP_OK) {
            return audio_error(L, err, "io_error");
        }
        lua_pushnumber(L, current);
        return 1;
    }
#endif
    return audio_error(L, ESP_ERR_NOT_FOUND, "not_available");
}

static int audio_output_mute(lua_State *L)
{
    bool set = !lua_isnoneornil(L, 1);
    bool mute = false;
    if (set) {
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        mute = lua_toboolean(L, 1);
    }
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    audio_mixer_handle_t mixer = NULL;
    if (audio_hub_get_mixer(&mixer) == ESP_OK) {
        if (set) {
            return audio_ok(L, audio_mixer_set_output_mute(mixer, mute), "io_error");
        }
        esp_err_t err = audio_mixer_get_output_mute(mixer, &mute);
        if (err != ESP_OK) {
            return audio_error(L, err, "io_error");
        }
        lua_pushboolean(L, mute);
        return 1;
    }
#else
    (void)mute;
#endif
    return audio_error(L, ESP_ERR_NOT_FOUND, "not_available");
}

static int audio_input_mute(lua_State *L)
{
    bool set = !lua_isnoneornil(L, 1);
    bool mute = false;
    if (set) {
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        mute = lua_toboolean(L, 1);
    }
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    audio_capture_handle_t capture = NULL;
    if (audio_hub_get_capture(&capture) == ESP_OK) {
        if (set) {
            return audio_ok(L, audio_capture_set_input_mute(capture, mute), "io_error");
        }
        esp_err_t err = audio_capture_get_input_mute(capture, &mute);
        if (err != ESP_OK) {
            return audio_error(L, err, "io_error");
        }
        lua_pushboolean(L, mute);
        return 1;
    }
#else
    (void)mute;
#endif
    return audio_error(L, ESP_ERR_NOT_FOUND, "not_available");
}

int luaopen_audio(lua_State *L)
{
    audio_register_input(L);
    audio_register_output(L);
    audio_register_converter(L);
    audio_register_meter(L);
    audio_register_spectrum(L);
    audio_register_reader(L);
    audio_register_player(L);
    audio_register_sampler(L);
    audio_register_encoder(L);
    audio_register_decoder(L);
    audio_register_writer(L);
    static const luaL_Reg functions[] = {
        {"decoder", lua_audio_decoder_new}, {"encoder", lua_audio_encoder_new},
        {"converter", lua_audio_converter_new}, {"meter", lua_audio_meter_new},
        {"spectrum", lua_audio_spectrum_new},
        {"reader", lua_audio_reader_new}, {"writer", lua_audio_writer_new},
        {"player", lua_audio_player_new}, {"sampler", lua_audio_sampler_new},
        {"open_input", lua_audio_input_new}, {"open_output", lua_audio_output_new},
        {"info", audio_info}, {"output_volume", audio_output_volume},
        {"output_mute", audio_output_mute}, {"input_gain", audio_input_gain},
        {"input_mute", audio_input_mute}, {NULL, NULL},
    };
    luaL_newlib(L, functions);
    audio_register_pcm(L);
    return 1;
}

esp_err_t lua_module_audio_register(claw_lua_runtime_handle_t runtime, audio_service_handle_t service)
{
    if (!runtime || !service) {
        return ESP_ERR_INVALID_ARG;
    }
    return claw_lua_runtime_register_module(runtime, "audio", luaopen_audio, service, NULL);
}

static esp_err_t audio_install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_audio_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_audio_desc = {.id = "audio", .install = audio_install};
