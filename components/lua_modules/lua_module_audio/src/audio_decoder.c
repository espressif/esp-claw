/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include "audio_playback.h"
#include "esp_audio_simple_dec.h"
#include "esp_aac_dec.h"
#include "esp_opus_dec.h"
#include "esp_pcm_dec.h"
#include "esp_g711_dec.h"
#include "esp_log.h"

#define AUDIO_STREAM_MAX_PACKET_BYTES 8192
#define AUDIO_STREAM_MAX_PCM_BYTES (48 * 120 * 2 * 2)
#define AUDIO_ADTS_HEADER_BYTES 7

static const char *TAG = "audio_decoder";

typedef enum { STREAM_AAC, STREAM_OPUS, STREAM_PCM, STREAM_G711A, STREAM_G711U, STREAM_MP3 } stream_kind_t;

static const char *stream_format_name(stream_kind_t kind)
{
    static const char *const names[] = {"aac", "opus", "pcm", "g711a", "g711u", "mp3"};
    return (unsigned)kind < sizeof(names) / sizeof(names[0]) ? names[kind] : "unknown";
}

typedef struct {
    claw_lua_guard_t guard;
    esp_audio_simple_dec_handle_t decoder;
    esp_audio_simple_dec_cfg_t config;
    union {
        esp_aac_dec_cfg_t aac;
        esp_opus_dec_cfg_t opus;
        esp_pcm_dec_cfg_t pcm;
        esp_g711_dec_cfg_t g711;
    } codec;
    stream_kind_t kind;
    audio_format_t source, output;
    audio_converter_t converter;
    uint8_t *encoded, *pcm, *pending;
    size_t encoded_bytes, pcm_bytes, pcm_offset, pending_bytes, pending_offset;
    uint64_t consumed, produced;
    esp_err_t error;
    bool source_known, ending, tail_done, mp3_eos_done;
} lua_stream_decoder_t;

static esp_err_t stream_error(esp_audio_err_t error)
{
    if (error == ESP_AUDIO_ERR_OK) {
        return ESP_OK;
    }
    if (error == ESP_AUDIO_ERR_MEM_LACK || error == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
        return ESP_ERR_NO_MEM;
    }
    return error == ESP_AUDIO_ERR_NOT_SUPPORT ? ESP_ERR_NOT_SUPPORTED : ESP_FAIL;
}

static bool stream_needs_stack(lua_stream_decoder_t *d)
{
    return d->kind == STREAM_AAC || d->kind == STREAM_OPUS || d->kind == STREAM_MP3;
}

static lua_stream_decoder_t *check_stream_decoder(lua_State *L)
{
    lua_stream_decoder_t *d = luaL_checkudata(L, 1, AUDIO_DECODER_META);
    luaL_argcheck(L, d->decoder != NULL, 1, "decoder is closed");
    return d;
}

static void stream_decoder_release(claw_lua_guard_t *guard)
{
    lua_stream_decoder_t *d = (lua_stream_decoder_t *)guard;
    if (d->decoder) {
        esp_audio_simple_dec_close(d->decoder); d->decoder = NULL;
    }
    audio_converter_destroy(&d->converter);
    free(d->encoded); d->encoded = NULL;
    free(d->pcm); d->pcm = NULL;
    d->pending = NULL;
    claw_lua_guard_detach(guard);
}

static int stream_decoder_close(lua_State *L)
{
    stream_decoder_release(&((lua_stream_decoder_t *)luaL_checkudata(L, 1, AUDIO_DECODER_META))->guard);
    return audio_ok(L, ESP_OK, "decode_error");
}

int lua_audio_decoder_new(lua_State *L)
{
    static const char *const formats[] = {"aac", "opus", "pcm", "g711a", "g711u", "mp3", NULL};
    static const esp_audio_simple_dec_type_t types[] = {
        ESP_AUDIO_SIMPLE_DEC_TYPE_AAC, ESP_AUDIO_SIMPLE_DEC_TYPE_RAW_OPUS, ESP_AUDIO_SIMPLE_DEC_TYPE_PCM,
        ESP_AUDIO_SIMPLE_DEC_TYPE_G711A, ESP_AUDIO_SIMPLE_DEC_TYPE_G711U, ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
    };
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "path"); bool no_path = lua_isnil(L, -1); lua_pop(L, 1);
    luaL_argcheck(L, no_path, 1, "decoder does not accept path");
    lua_getfield(L, 1, "format"); int kind = luaL_checkoption(L, -1, NULL, formats); lua_pop(L, 1);
    audio_format_t output = audio_parse_format_field(L, 1, "output", false, false, false, NULL, true);
    audio_format_t source = {0};
    if (kind != STREAM_AAC && kind != STREAM_MP3) {
        source = audio_parse_format_field(L, 1, "input", true, true, true, NULL, false);
        luaL_argcheck(L, source.bits == 16, 1, "decoder input bits must be 16");
        if (kind == STREAM_OPUS) {
            luaL_argcheck(L, source.sample_rate == 8000 || source.sample_rate == 12000 || source.sample_rate == 16000 ||
                          source.sample_rate == 24000 || source.sample_rate == 48000, 1, "unsupported Opus source rate");
        } else if (kind == STREAM_G711A || kind == STREAM_G711U) {
            luaL_argcheck(L, source.sample_rate == 8000, 1, "G711 source rate must be 8000");
        }
    }
    lua_stream_decoder_t *d = lua_newuserdata(L, sizeof(*d)); memset(d, 0, sizeof(*d));
    luaL_setmetatable(L, AUDIO_DECODER_META);
    claw_lua_guard_attach(L, &d->guard, "audio.decoder", stream_decoder_release);
    d->kind = kind; d->source = source; d->output = output;
    if (stream_needs_stack(d) && audio_stack_available() < AUDIO_CODEC_STACK_HEADROOM_BYTES) {
        return audio_error(L, ESP_ERR_NO_MEM, "decode_error");
    }
    esp_err_t err = audio_playback_init();
    if (err != ESP_OK) {
        return audio_error(L, err, "decode_error");
    }
#if !CONFIG_AUDIO_DECODER_MP3_SUPPORT
    if (d->kind == STREAM_MP3) {
        return audio_error(L, ESP_ERR_NOT_SUPPORTED, "decode_error");
    }
#endif
    d->config = (esp_audio_simple_dec_cfg_t) {
        .dec_type = types[kind], .use_frame_dec = d->kind != STREAM_MP3
    };
    switch (d->kind) {
    case STREAM_MP3:
        break;
    case STREAM_AAC:
        d->codec.aac = (esp_aac_dec_cfg_t) ESP_AAC_DEC_CONFIG_DEFAULT();
        d->config.dec_cfg = &d->codec.aac; d->config.cfg_size = sizeof(d->codec.aac); break;
    case STREAM_OPUS:
        d->codec.opus = (esp_opus_dec_cfg_t) {
            .sample_rate = source.sample_rate, .channel = source.channels, .frame_duration = ESP_OPUS_DEC_FRAME_DURATION_120_MS
        };
        d->config.dec_cfg = &d->codec.opus; d->config.cfg_size = sizeof(d->codec.opus); break;
    case STREAM_PCM:
        d->codec.pcm = (esp_pcm_dec_cfg_t) {
            .sample_rate = source.sample_rate, .channel = source.channels, .bits_per_sample = source.bits
        };
        d->config.dec_cfg = &d->codec.pcm; d->config.cfg_size = sizeof(d->codec.pcm); break;
    default:
        d->codec.g711 = (esp_g711_dec_cfg_t) {
            .channel = source.channels
        };
        d->config.dec_cfg = &d->codec.g711; d->config.cfg_size = sizeof(d->codec.g711); break;
    }
    err = stream_error(esp_audio_simple_dec_open(&d->config, &d->decoder));
    if (err == ESP_OK) {
        d->encoded = audio_work_alloc(AUDIO_STREAM_MAX_PACKET_BYTES);
        d->pcm = audio_work_alloc(AUDIO_STREAM_MAX_PCM_BYTES);
        if (!d->encoded || !d->pcm) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err != ESP_OK) {
        stream_decoder_release(&d->guard);
        return audio_error(L, err, "decode_error");
    }
    return 1;
}

static esp_err_t stream_commit_pcm(lua_stream_decoder_t *d, size_t decoded_size)
{
    esp_audio_simple_dec_info_t info = {0};
    esp_err_t err = stream_error(esp_audio_simple_dec_get_info(d->decoder, &info));
    audio_format_t source = {.sample_rate = info.sample_rate, .channels = info.channel, .bits = info.bits_per_sample};
    if (err != ESP_OK || audio_format_complete(&source) != ESP_OK || !audio_format_supported(&source) || decoded_size % source.bytes_per_frame) {
        return ESP_FAIL;
    }
    if (d->source_known) {
        if (!audio_format_equal(&source, &d->source)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
    } else {
        if (d->kind != STREAM_AAC && d->kind != STREAM_MP3 && !audio_format_equal(&source, &d->source)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        d->source = source;
        err = audio_converter_create(&d->converter, &source, &d->output);
        if (err == ESP_OK) {
            err = audio_converter_prepare(&d->converter, (source.sample_rate * AUDIO_PCM_BLOCK_MS / 1000) * source.bytes_per_frame);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "converter %u -> %u: %s", (unsigned)source.sample_rate, (unsigned)d->output.sample_rate, esp_err_to_name(err));
            return err;
        }
        d->source_known = true;
    }
    d->pcm_bytes = decoded_size;
    d->pcm_offset = 0;
    return ESP_OK;
}

static esp_err_t stream_decode_frame(lua_stream_decoder_t *d)
{
    if (stream_needs_stack(d) && audio_stack_available() < AUDIO_CODEC_STACK_HEADROOM_BYTES) {
        return ESP_ERR_NO_MEM;
    }
    esp_audio_simple_dec_raw_t raw = {.buffer = d->encoded, .len = d->encoded_bytes};
    esp_audio_simple_dec_out_t frame = {.buffer = d->pcm, .len = AUDIO_STREAM_MAX_PCM_BYTES};
    esp_audio_err_t codec_error = esp_audio_simple_dec_process(d->decoder, &raw, &frame);
    esp_err_t err = stream_error(codec_error);
    if (err != ESP_OK || raw.consumed != d->encoded_bytes || frame.decoded_size > AUDIO_STREAM_MAX_PCM_BYTES) {
        ESP_LOGE(TAG, "frame: codec=%d consumed=%u/%u needed=%u", codec_error, (unsigned)raw.consumed, (unsigned)d->encoded_bytes, (unsigned)frame.needed_size);
        return err == ESP_OK ? ESP_FAIL : err;
    }
    d->encoded_bytes = 0;
    if (!frame.decoded_size) {
        return ESP_OK;
    }
    return stream_commit_pcm(d, frame.decoded_size);
}

static esp_err_t stream_decode_mp3(lua_stream_decoder_t *d, const uint8_t *data, size_t bytes, bool eos, size_t *taken)
{
    if (audio_stack_available() < AUDIO_CODEC_STACK_HEADROOM_BYTES) {
        return ESP_ERR_NO_MEM;
    }
    *taken = 0;
    esp_audio_simple_dec_raw_t raw = {.buffer = (uint8_t *)data, .len = (uint32_t)bytes, .eos = eos};
    esp_audio_simple_dec_out_t frame = {.buffer = d->pcm, .len = AUDIO_STREAM_MAX_PCM_BYTES};
    esp_audio_err_t codec_error = esp_audio_simple_dec_process(d->decoder, &raw, &frame);
    esp_err_t err = stream_error(codec_error);
    if (err != ESP_OK || raw.consumed > bytes || frame.decoded_size > AUDIO_STREAM_MAX_PCM_BYTES) {
        ESP_LOGE(TAG, "mp3: codec=%d consumed=%u/%u needed=%u", codec_error, (unsigned)raw.consumed, (unsigned)bytes, (unsigned)frame.needed_size);
        return err == ESP_OK ? ESP_FAIL : err;
    }
    *taken = raw.consumed;
    /* Guard against stalled stream parsing without progress or EOF drain. */
    if (!eos && bytes > 0 && raw.consumed == 0 && frame.decoded_size == 0) {
        return ESP_FAIL;
    }
    if (frame.decoded_size > 0) {
        return stream_commit_pcm(d, frame.decoded_size);
    }
    if (eos) {
        d->mp3_eos_done = true;
    }
    return ESP_OK;
}

/* ADTS framing stays outside the codec so finish can reject a truncated final frame. */
static esp_err_t stream_accept(lua_stream_decoder_t *d, const uint8_t *data, size_t bytes, size_t *taken)
{
    size_t target;
    if (d->kind == STREAM_OPUS) {
        target = bytes;
    } else if (d->kind == STREAM_AAC) {
        target = AUDIO_ADTS_HEADER_BYTES;
        if (d->encoded_bytes >= AUDIO_ADTS_HEADER_BYTES) {
            const uint8_t *h = d->encoded;
            if (h[0] != 0xff || (h[1] & 0xf6) != 0xf0 || (h[6] & 3)) {
                return ESP_FAIL;
            }
            target = ((h[3] & 3) << 11) | (h[4] << 3) | (h[5] >> 5);
            if (target <= (h[1] & 1 ? AUDIO_ADTS_HEADER_BYTES : AUDIO_ADTS_HEADER_BYTES + 2) || target > AUDIO_STREAM_MAX_PACKET_BYTES) {
                return ESP_FAIL;
            }
        }
    } else {
        target = d->kind == STREAM_PCM ? d->source.bytes_per_frame : d->source.channels;
        size_t frames = bytes / target;
        size_t block_frames = d->source.sample_rate * AUDIO_PCM_BLOCK_MS / 1000;
        if (block_frames > AUDIO_STREAM_MAX_PACKET_BYTES / target) {
            block_frames = AUDIO_STREAM_MAX_PACKET_BYTES / target;
        }
        if (!d->encoded_bytes && frames) {
            target *= frames < block_frames ? frames : block_frames;
        }
    }
    size_t count = target - d->encoded_bytes;
    if (count > bytes) {
        count = bytes;
    }
    memcpy(d->encoded + d->encoded_bytes, data, count);
    d->encoded_bytes += count; *taken = count;
    // A complete ADTS header is parsed before accepting its payload.
    if (d->kind == STREAM_AAC && target == AUDIO_ADTS_HEADER_BYTES) {
        return ESP_OK;
    }
    return d->encoded_bytes == target ? stream_decode_frame(d) : ESP_OK;
}

static esp_err_t stream_convert(lua_stream_decoder_t *d)
{
    uint32_t bytes = d->pcm_bytes - d->pcm_offset;
    uint32_t block = d->source.sample_rate * AUDIO_PCM_BLOCK_MS / 1000 * d->source.bytes_per_frame;
    if (bytes > block) {
        bytes = block;
    }
    uint32_t produced = 0;
    esp_err_t err = audio_converter_process(&d->converter, d->pcm + d->pcm_offset, bytes, &d->pending, &produced);
    if (err == ESP_OK) {
        d->pcm_offset += bytes;
        d->pending_bytes = produced; d->pending_offset = 0;
        if (d->pcm_offset == d->pcm_bytes) {
            d->pcm_offset = d->pcm_bytes = 0;
        }
    }
    return err;
}

static int stream_decoder_decode_into(lua_State *L)
{
    lua_stream_decoder_t *d = check_stream_decoder(L);
    size_t bytes = 0;
    const uint8_t *data = audio_bytes(L, 2, 4, 1, &bytes);
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_check(L, 3);
    size_t capacity = claw_lua_buffer_capacity(buffer);
    capacity -= capacity % d->output.bytes_per_frame;
    luaL_argcheck(L, capacity >= d->output.bytes_per_frame, 3, "output must fit a PCM frame");
    luaL_argcheck(L, d->kind != STREAM_OPUS || bytes <= AUDIO_STREAM_MAX_PACKET_BYTES, 2, "Opus packet too large");
    if (d->error || (d->ending && bytes)) {
        return audio_error(L, ESP_ERR_INVALID_STATE, "decode_error");
    }
    uint8_t *out = claw_lua_buffer_data(buffer);
    size_t consumed = 0, produced = 0;
    while (produced < capacity) {
        claw_lua_runtime_check_interrupt(L);
        if (d->pending_offset < d->pending_bytes) {
            size_t count = d->pending_bytes - d->pending_offset;
            if (count > capacity - produced) {
                count = capacity - produced;
            }
            memcpy(out + produced, d->pending + d->pending_offset, count);
            d->pending_offset += count; produced += count;
        } else if (d->pcm_bytes) {
            d->error = stream_convert(d);
        } else if (consumed < bytes) {
            size_t taken = 0;
            d->error = d->kind == STREAM_MP3
                       ? stream_decode_mp3(d, data + consumed, bytes - consumed, false, &taken)
                       : stream_accept(d, data + consumed, bytes - consumed, &taken);
            consumed += taken;
        } else if (d->kind == STREAM_MP3 && d->ending && !d->mp3_eos_done) {
            size_t taken = 0;
            d->error = stream_decode_mp3(d, NULL, 0, true, &taken);
        } else if (d->ending && !d->tail_done) {
            uint32_t tail = 0;
            d->error = d->source_known ? audio_converter_finish(&d->converter, &d->pending, &tail) : ESP_OK;
            d->pending_bytes = tail; d->pending_offset = 0; d->tail_done = true;
        } else {
            break;
        }
        if (d->error) {
            d->consumed += consumed; d->produced += produced;
            return audio_error(L, d->error, "decode_error");
        }
    }
    d->consumed += consumed; d->produced += produced;
    lua_pushinteger(L, consumed); lua_pushinteger(L, produced);
    return 2;
}

static int stream_decoder_finish(lua_State *L)
{
    lua_stream_decoder_t *d = check_stream_decoder(L);
    if (d->error) {
        return audio_error(L, ESP_ERR_INVALID_STATE, "decode_error");
    }
    if (d->encoded_bytes) {
        d->error = ESP_FAIL;
        return audio_error(L, d->error, "decode_error");
    }
    d->ending = true;
    lua_pushboolean(L, true);
    return 1;
}

static int stream_decoder_reset(lua_State *L)
{
    lua_stream_decoder_t *d = check_stream_decoder(L);
    if (stream_needs_stack(d) && audio_stack_available() < AUDIO_CODEC_STACK_HEADROOM_BYTES) {
        return audio_error(L, ESP_ERR_NO_MEM, "decode_error");
    }
    d->error = stream_error(esp_audio_simple_dec_reset(d->decoder));
    audio_converter_destroy(&d->converter);
    d->pending = NULL; d->pending_bytes = d->pending_offset = 0;
    d->encoded_bytes = d->pcm_bytes = d->pcm_offset = 0;
    d->source_known = d->ending = d->tail_done = d->mp3_eos_done = false;
    d->consumed = d->produced = 0;
    return audio_ok(L, d->error, "decode_error");
}

static int stream_decoder_info(lua_State *L)
{
    lua_stream_decoder_t *d = check_stream_decoder(L);
    lua_newtable(L);
    lua_pushstring(L, stream_format_name(d->kind)); lua_setfield(L, -2, "format");
    if (d->source_known || (d->kind != STREAM_AAC && d->kind != STREAM_MP3)) {
        lua_audio_push_format(L, &d->source); lua_setfield(L, -2, "input");
    }
    lua_audio_push_format(L, &d->output); lua_setfield(L, -2, "output");
    return 1;
}

static int stream_decoder_status(lua_State *L)
{
    lua_stream_decoder_t *d = check_stream_decoder(L);
    lua_newtable(L);
    bool eof = d->ending && (d->kind != STREAM_MP3 || d->mp3_eos_done) && d->tail_done &&
               d->pending_offset == d->pending_bytes && !d->pcm_bytes;
    lua_pushstring(L, d->error ? "failed" : eof ? "finished" : d->ending ? "finishing" : "open"); lua_setfield(L, -2, "state");
    audio_set_bool(L, "eof", eof && !d->error);
    audio_set_count(L, "pending_bytes", d->pending_bytes - d->pending_offset);
    audio_set_count(L, "pending_source_bytes", d->pcm_bytes - d->pcm_offset);
    audio_set_count(L, "pending_encoded_bytes", d->encoded_bytes);
    audio_set_count(L, "consumed_bytes", d->consumed); audio_set_count(L, "produced_bytes", d->produced);
    lua_pushstring(L, esp_err_to_name(d->error)); lua_setfield(L, -2, "last_error");
    return 1;
}

void audio_register_decoder(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"decode_into", stream_decoder_decode_into}, {"finish", stream_decoder_finish}, {"reset", stream_decoder_reset},
        {"info", stream_decoder_info}, {"status", stream_decoder_status}, {"close", stream_decoder_close}, {NULL, NULL},
    };
    audio_create_meta(L, AUDIO_DECODER_META, methods, stream_decoder_close, NULL);
}
