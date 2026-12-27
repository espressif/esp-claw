/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_encoding.h"
#if CONFIG_AUDIO_ENCODER_AAC_SUPPORT
#include "esp_aac_enc.h"
#endif
#if CONFIG_AUDIO_ENCODER_OPUS_SUPPORT
#include "esp_opus_enc.h"
#endif

#define AUDIO_ENCODING_MAX_FRAME_BYTES (16 * 1024)
#define AUDIO_ENCODING_MAX_PACKET_BYTES (16 * 1024)

struct audio_encoding {
    audio_encoding_config_t config;
    audio_encoding_stats_t stats;
    audio_converter_t converter;
    void *codec;
    uint8_t *pcm;
    uint8_t *packet;
    size_t frame_bytes;
    size_t packet_bytes;
    size_t pending;
    size_t block_bytes;
};

static esp_err_t encoding_error(esp_audio_err_t error)
{
    if (error == ESP_AUDIO_ERR_OK) {
        return ESP_OK;
    }
    if (error == ESP_AUDIO_ERR_MEM_LACK) {
        return ESP_ERR_NO_MEM;
    }
    if (error == ESP_AUDIO_ERR_INVALID_PARAMETER) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_FAIL;
}

const char *audio_encoding_name(audio_encoding_kind_t kind)
{
    return kind == AUDIO_ENCODING_AAC ? "aac" : kind == AUDIO_ENCODING_OPUS ? "opus" : "wav";
}

void audio_encoding_delete(audio_encoding_handle_t e)
{
    if (!e) {
        return;
    }
    if (e->codec) {
        if (e->config.kind == AUDIO_ENCODING_AAC) {
#if CONFIG_AUDIO_ENCODER_AAC_SUPPORT
            esp_aac_enc_close(e->codec);
#endif
        } else {
#if CONFIG_AUDIO_ENCODER_OPUS_SUPPORT
            esp_opus_enc_close(e->codec);
#endif
        }
        e->codec = NULL;
    }
    audio_converter_destroy(&e->converter);
    free(e->pcm); e->pcm = NULL;
    free(e->packet); e->packet = NULL;
    free(e); e = NULL;
}

static esp_err_t encoding_converter(audio_encoding_handle_t e)
{
    esp_err_t err = audio_converter_create(&e->converter, &e->config.input, &e->config.output);
    if (err == ESP_OK) {
        err = audio_converter_prepare(&e->converter, e->block_bytes);
    }
    return err;
}

esp_err_t audio_encoding_create(const audio_encoding_config_t *config, audio_encoding_handle_t *out)
{
    if (!config || !out || !audio_format_supported(&config->input) || !audio_format_supported(&config->output) || config->input.bits != 16 || config->output.bits != 16 || (config->kind < AUDIO_ENCODING_WAV || config->kind > AUDIO_ENCODING_OPUS)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (config->kind != AUDIO_ENCODING_WAV && audio_stack_available() < AUDIO_CODEC_STACK_HEADROOM_BYTES) {
        return ESP_ERR_NO_MEM;
    }
    audio_encoding_handle_t e = calloc(1, sizeof(*e));
    if (!e) {
        return ESP_ERR_NO_MEM;
    }
    e->config = *config;
    e->block_bytes = (size_t)config->input.sample_rate * AUDIO_PCM_BLOCK_MS / 1000 * config->input.bytes_per_frame;
    esp_err_t err = encoding_converter(e);
    int frame = 0, packet = 0;
    if (err == ESP_OK && config->kind == AUDIO_ENCODING_AAC) {
#if CONFIG_AUDIO_ENCODER_AAC_SUPPORT
        esp_aac_enc_config_t cfg = {.sample_rate = config->output.sample_rate, .channel = config->output.channels, .bits_per_sample = 16, .bitrate = config->bitrate, .adts_used = true};
        err = encoding_error(esp_aac_enc_open(&cfg, sizeof(cfg), &e->codec));
        if (err == ESP_OK) {
            err = encoding_error(esp_aac_enc_get_frame_size(e->codec, &frame, &packet));
        }
#else
        err = ESP_ERR_NOT_SUPPORTED;
#endif
    } else if (err == ESP_OK && config->kind == AUDIO_ENCODING_OPUS) {
#if CONFIG_AUDIO_ENCODER_OPUS_SUPPORT
        esp_opus_enc_config_t cfg = ESP_OPUS_ENC_CONFIG_DEFAULT();
        cfg.sample_rate = config->output.sample_rate; cfg.channel = config->output.channels;
        cfg.bitrate = config->bitrate ? config->bitrate : ESP_OPUS_BITRATE_AUTO;
        if (config->complexity > 10 || config->application > AUDIO_OPUS_APP_LOWDELAY ||
                (config->dtx && (config->application != AUDIO_OPUS_APP_VOIP ||
                                 (cfg.sample_rate != 8000 && cfg.sample_rate != 12000 && cfg.sample_rate != 16000)))) {
            err = ESP_ERR_INVALID_ARG;
        }
        cfg.complexity = config->complexity;
        cfg.enable_vbr = config->vbr;
        cfg.enable_fec = config->fec;
        cfg.enable_dtx = config->dtx;
        switch (config->application) {
        case AUDIO_OPUS_APP_AUDIO: cfg.application_mode = ESP_OPUS_ENC_APPLICATION_AUDIO; break;
        case AUDIO_OPUS_APP_LOWDELAY: cfg.application_mode = ESP_OPUS_ENC_APPLICATION_LOWDELAY; break;
        default: cfg.application_mode = ESP_OPUS_ENC_APPLICATION_VOIP; break;
        }
        switch (config->frame_ms) {
        case 10: cfg.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_10_MS; break;
        case 20: cfg.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_20_MS; break;
        case 40: cfg.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_40_MS; break;
        case 60: cfg.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS; break;
        default: err = ESP_ERR_INVALID_ARG; break;
        }
        if (err == ESP_OK) {
            err = encoding_error(esp_opus_enc_open(&cfg, sizeof(cfg), &e->codec));
        }
        if (err == ESP_OK) {
            err = encoding_error(esp_opus_enc_get_frame_size(e->codec, &frame, &packet));
        }
#else
        err = ESP_ERR_NOT_SUPPORTED;
#endif
    }
    if (err == ESP_OK && config->kind != AUDIO_ENCODING_WAV) {
        if (frame <= 0 || frame % config->output.bytes_per_frame || frame > AUDIO_ENCODING_MAX_FRAME_BYTES || packet <= 0 || packet > AUDIO_ENCODING_MAX_PACKET_BYTES) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            e->frame_bytes = frame; e->packet_bytes = packet;
            e->pcm = audio_work_alloc(frame); e->packet = audio_work_alloc(packet);
            if (!e->pcm || !e->packet) {
                err = ESP_ERR_NO_MEM;
            }
        }
    }
    if (err != ESP_OK) {
        audio_encoding_delete(e);
        return err;
    }
    *out = e;
    return ESP_OK;
}

/* A Lua emitter may raise while allocating; leave the core terminal until it returns. */
static esp_err_t encoding_emit(audio_encoding_handle_t e, const uint8_t *data, size_t bytes, audio_encoding_emit_t emit, void *ctx)
{
    e->stats.state = AUDIO_ENCODING_FAILED; e->stats.error = ESP_ERR_NO_MEM;
    esp_err_t err = emit(data, bytes, ctx);
    e->stats.error = err;
    if (err == ESP_OK) {
        e->stats.state = AUDIO_ENCODING_OPEN;
        e->stats.bytes += bytes;
        if (e->config.kind != AUDIO_ENCODING_WAV) {
            e->stats.packets++;
        }
    }
    return err;
}

static esp_err_t encoding_frame(audio_encoding_handle_t e, audio_encoding_emit_t emit, void *ctx)
{
    esp_audio_enc_in_frame_t input = {.buffer = e->pcm, .len = e->frame_bytes};
    esp_audio_enc_out_frame_t output = {.buffer = e->packet, .len = e->packet_bytes};
    esp_audio_err_t result = ESP_AUDIO_ERR_NOT_SUPPORT;
    if (e->config.kind == AUDIO_ENCODING_AAC) {
#if CONFIG_AUDIO_ENCODER_AAC_SUPPORT
        result = esp_aac_enc_process(e->codec, &input, &output);
#endif
    } else if (e->config.kind == AUDIO_ENCODING_OPUS) {
#if CONFIG_AUDIO_ENCODER_OPUS_SUPPORT
        result = esp_opus_enc_process(e->codec, &input, &output);
#endif
    }
    esp_err_t err = encoding_error(result);
    if (err == ESP_OK && (!output.encoded_bytes || output.encoded_bytes > e->packet_bytes)) {
        err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) {
        err = encoding_emit(e, e->packet, output.encoded_bytes, emit, ctx);
    }
    if (err == ESP_OK) {
        e->pending = 0;
    }
    return err;
}

static esp_err_t encoding_feed(audio_encoding_handle_t e, const uint8_t *pcm, size_t bytes, audio_encoding_emit_t emit, void *ctx)
{
    if (e->config.kind == AUDIO_ENCODING_WAV) {
        return bytes ? encoding_emit(e, pcm, bytes, emit, ctx) : ESP_OK;
    }
    while (bytes) {
        size_t count = e->frame_bytes - e->pending;
        if (count > bytes) {
            count = bytes;
        }
        memcpy(e->pcm + e->pending, pcm, count);
        e->pending += count; pcm += count; bytes -= count;
        if (e->pending == e->frame_bytes) {
            esp_err_t err = encoding_frame(e, emit, ctx);
            if (err != ESP_OK) {
                return err;
            }
        }
    }
    return ESP_OK;
}

static esp_err_t encoding_fail(audio_encoding_handle_t e, esp_err_t error)
{
    if (error != ESP_OK) {
        e->stats.state = AUDIO_ENCODING_FAILED;
        e->stats.error = error;
    }
    return error;
}

esp_err_t audio_encoding_write(audio_encoding_handle_t e, const void *pcm, size_t bytes, audio_encoding_emit_t emit, void *ctx)
{
    if (!e || !emit || (!pcm && bytes) || bytes > e->block_bytes || bytes % e->config.input.bytes_per_frame) {
        return ESP_ERR_INVALID_ARG;
    }
    if (e->stats.state != AUDIO_ENCODING_OPEN) {
        return ESP_ERR_INVALID_STATE;
    }
    if (e->config.kind != AUDIO_ENCODING_WAV && audio_stack_available() < AUDIO_CODEC_STACK_HEADROOM_BYTES) {
        return encoding_fail(e, ESP_ERR_NO_MEM);
    }
    if (!bytes) {
        return ESP_OK;
    }
    size_t frames = bytes / e->config.input.bytes_per_frame;
    if (frames > UINT64_MAX - e->stats.input_frames) {
        return ESP_ERR_INVALID_SIZE;
    }
    e->stats.input_frames += frames;
    uint8_t *converted = NULL; uint32_t converted_bytes = 0;
    esp_err_t err = audio_converter_process(&e->converter, pcm, bytes, &converted, &converted_bytes);
    if (err == ESP_OK) {
        err = encoding_feed(e, converted, converted_bytes, emit, ctx);
    }
    return encoding_fail(e, err);
}

esp_err_t audio_encoding_finish(audio_encoding_handle_t e, audio_encoding_emit_t emit, void *ctx)
{
    if (!e || !emit) {
        return ESP_ERR_INVALID_ARG;
    }
    if (e->stats.state == AUDIO_ENCODING_FINISHED) {
        return ESP_OK;
    }
    if (e->stats.state != AUDIO_ENCODING_OPEN) {
        return ESP_ERR_INVALID_STATE;
    }
    if (e->config.kind != AUDIO_ENCODING_WAV && audio_stack_available() < AUDIO_CODEC_STACK_HEADROOM_BYTES) {
        return encoding_fail(e, ESP_ERR_NO_MEM);
    }
    uint8_t *tail = NULL; uint32_t bytes = 0;
    esp_err_t err = audio_converter_finish(&e->converter, &tail, &bytes);
    if (err == ESP_OK) {
        err = encoding_feed(e, tail, bytes, emit, ctx);
    }
    if (err == ESP_OK && e->pending) {
        size_t padding = e->frame_bytes - e->pending;
        memset(e->pcm + e->pending, 0, padding);
        e->stats.padding_frames += padding / e->config.output.bytes_per_frame;
        err = encoding_frame(e, emit, ctx);
    }
    if (err == ESP_OK) {
        e->stats.state = AUDIO_ENCODING_FINISHED;
    }
    return encoding_fail(e, err);
}

esp_err_t audio_encoding_reset(audio_encoding_handle_t e)
{
    if (!e) {
        return ESP_ERR_INVALID_ARG;
    }
    if (e->config.kind != AUDIO_ENCODING_WAV && audio_stack_available() < AUDIO_CODEC_STACK_HEADROOM_BYTES) {
        return encoding_fail(e, ESP_ERR_NO_MEM);
    }
    esp_err_t err = ESP_OK;
    if (e->config.kind == AUDIO_ENCODING_AAC) {
#if CONFIG_AUDIO_ENCODER_AAC_SUPPORT
        err = encoding_error(esp_aac_enc_reset(e->codec));
#else
        err = ESP_ERR_NOT_SUPPORTED;
#endif
    } else if (e->config.kind == AUDIO_ENCODING_OPUS) {
#if CONFIG_AUDIO_ENCODER_OPUS_SUPPORT
        err = encoding_error(esp_opus_enc_reset(e->codec));
#else
        err = ESP_ERR_NOT_SUPPORTED;
#endif
    }
    audio_converter_destroy(&e->converter);
    if (err == ESP_OK) {
        err = encoding_converter(e);
    }
    if (err == ESP_OK) {
        e->pending = 0;
        e->stats = (audio_encoding_stats_t) {
            0
        };
    }
    return encoding_fail(e, err);
}

const audio_encoding_config_t *audio_encoding_config(audio_encoding_handle_t e)
{
    return e ? &e->config : NULL;
}
audio_encoding_stats_t audio_encoding_stats(audio_encoding_handle_t e)
{
    return e ? e->stats : (audio_encoding_stats_t) {
        .state = AUDIO_ENCODING_FAILED, .error = ESP_ERR_INVALID_ARG
    };
}
size_t audio_encoding_block_bytes(audio_encoding_handle_t e)
{
    return e ? e->block_bytes : 0;
}

audio_encoding_config_t audio_encoding_options(lua_State *L, int index, audio_encoding_kind_t kind, const audio_format_t *input)
{
    luaL_argcheck(L, input->bits == 16, index, "encoding requires 16-bit PCM");
    audio_format_t output = audio_parse_format_field(L, index, "output", false, false, false, input, false);
    luaL_argcheck(L, output.bits == 16, index, "encoding output requires 16-bit PCM");
    audio_encoding_config_t cfg = {.kind = kind, .input = *input, .output = output};
    cfg.bitrate = audio_option_integer(L, index, "bitrate", 0, 0, 510000);
    if (kind == AUDIO_ENCODING_OPUS) {
        static const char *const apps[] = {"voip", "audio", "lowdelay", NULL};
        cfg.frame_ms = audio_option_integer(L, index, "frame_ms", 20, 10, 60);
        luaL_argcheck(L, cfg.frame_ms == 10 || cfg.frame_ms == 20 || cfg.frame_ms == 40 || cfg.frame_ms == 60, index, "invalid Opus frame duration");
        if (!lua_isnoneornil(L, index)) {
            lua_getfield(L, index, "application");
            cfg.application = lua_isnil(L, -1) ? AUDIO_OPUS_APP_VOIP : (audio_opus_application_t)luaL_checkoption(L, -1, "voip", apps);
            lua_pop(L, 1);
        }
        cfg.complexity = (uint8_t)audio_option_integer(L, index, "complexity", 0, 0, 10);
        cfg.vbr = audio_option_boolean(L, index, "vbr", false);
        cfg.fec = audio_option_boolean(L, index, "fec", false);
        cfg.dtx = audio_option_boolean(L, index, "dtx", false);
        luaL_argcheck(L, !cfg.dtx || (cfg.application == AUDIO_OPUS_APP_VOIP &&
                                      (cfg.output.sample_rate == 8000 || cfg.output.sample_rate == 12000 || cfg.output.sample_rate == 16000)),
                      index, "Opus dtx requires voip application and 8000/12000/16000 Hz output");
    } else if (!lua_isnoneornil(L, index)) {
        static const char *const opus_only[] = {"frame_ms", "application", "complexity", "vbr", "fec", "dtx", NULL};
        for (size_t i = 0; opus_only[i]; ++i) {
            lua_getfield(L, index, opus_only[i]);
            bool absent = lua_isnil(L, -1);
            lua_pop(L, 1);
            luaL_argcheck(L, absent, index, "Opus-only option does not apply to this format");
        }
    }
    return cfg;
}

int audio_encoding_info(lua_State *L, audio_encoding_handle_t e)
{
    const audio_encoding_config_t *cfg = &e->config;
    lua_newtable(L);
    lua_pushstring(L, audio_encoding_name(cfg->kind)); lua_setfield(L, -2, "format");
    lua_audio_push_format(L, &cfg->input); lua_setfield(L, -2, "input");
    lua_audio_push_format(L, &cfg->output); lua_setfield(L, -2, "output");
    audio_set_count(L, "bitrate", cfg->bitrate);
    if (cfg->kind == AUDIO_ENCODING_OPUS) {
        audio_set_count(L, "frame_ms", cfg->frame_ms);
    }
    return 1;
}

int audio_encoding_status(lua_State *L, audio_encoding_handle_t e)
{
    const audio_encoding_config_t *cfg = &e->config;
    const audio_encoding_stats_t *stats = &e->stats;
    lua_newtable(L);
    lua_pushstring(L, stats->state == AUDIO_ENCODING_OPEN ? "open" : stats->state == AUDIO_ENCODING_FINISHED ? "finished" : "failed"); lua_setfield(L, -2, "state");
    lua_pushstring(L, audio_encoding_name(cfg->kind)); lua_setfield(L, -2, "format");
    audio_set_count(L, "input_frames", stats->input_frames); audio_set_count(L, "padding_frames", stats->padding_frames);
    audio_set_count(L, "bytes", stats->bytes); audio_set_count(L, "packets", stats->packets);
    audio_set_number(L, "duration_ms", (double)stats->input_frames * 1000 / cfg->input.sample_rate);
    lua_pushstring(L, esp_err_to_name(stats->error)); lua_setfield(L, -2, "last_error");
    return 1;
}
