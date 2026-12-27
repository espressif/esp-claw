/* SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */

#include "audio_pipeline.h"

#include <stdlib.h>
#include <string.h>

#include "esp_aac_dec.h"
#include "esp_adpcm_dec.h"
#include "esp_ae_bit_cvt.h"
#include "esp_ae_ch_cvt.h"
#include "esp_ae_rate_cvt.h"
#include "esp_alac_dec.h"
#include "esp_audio_dec.h"
#include "esp_extractor.h"
#include "esp_g711_dec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_opus_dec.h"
#include "esp_pcm_dec.h"
#include "esp_vorbis_dec.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "audio_pipe";

#define AUDIO_PIPE_POOL_SIZE          (30U * 1024U)
#define AUDIO_PIPE_POOL_ALIGN         16U
#define AUDIO_PIPE_INIT_PCM_BYTES     4096U
#define AUDIO_PIPE_RATE_COMPLEXITY    3
#define AUDIO_PIPE_RATE_INTERMEDIATE  48000U
#define AUDIO_PIPE_WAIT_OUTPUT_MS     10U

typedef struct {
    audio_playback_format_t src;
    audio_playback_format_t dst;
    void *rate;
    void *rate_second;
    void *channels;
    void *bits;
    uint8_t *work[2];
    size_t work_bytes;
    bool open;
    bool bypass;
} pipe_cvt_t;

struct audio_pipeline {
    audio_playback_format_t out_fmt;
    audio_playback_format_t src_fmt;
    uint32_t bitrate;
    int64_t duration_ms;
    int64_t position_ms;
    uint64_t decoded_frames;
    uint32_t last_packet_pts;
    bool has_packet_pts;
    audio_source_t *src;
    esp_extractor_handle_t extractor;
    esp_audio_dec_handle_t decoder;
    pipe_cvt_t cvt;
    uint8_t *dec_buf;
    size_t dec_cap;
    uint8_t *peek_buf;
    size_t peek_len;
    size_t peek_cap;
    uint32_t peek_pts;
    bool peek_eos;
    bool has_peek;
    bool eof_pending;
};

static void *pipe_work_alloc(size_t bytes)
{
    void *p = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static size_t frame_bytes(const audio_playback_format_t *fmt)
{
    return (size_t)fmt->channels * (fmt->bits / 8U);
}

static bool fmt_equal(const audio_playback_format_t *a, const audio_playback_format_t *b)
{
    return a->sample_rate == b->sample_rate && a->channels == b->channels && a->bits == b->bits;
}

static int ext_read_cb(void *buf, uint32_t size, void *ctx)
{
    audio_source_t *src = ctx;
    return src->ops->read(src, buf, size);
}

static int ext_seek_cb(uint32_t position, void *ctx)
{
    audio_source_t *src = ctx;
    return src->ops->seek(src, (int64_t)position);
}

static uint32_t ext_size_cb(void *ctx)
{
    audio_source_t *src = ctx;
    uint64_t sz = src->ops->size(src);
    /* Unbounded live streams report the maximum so the extractor never hits a false EOF. */
    return (sz == 0 || sz > UINT32_MAX) ? UINT32_MAX : (uint32_t)sz;
}

static void cvt_close(pipe_cvt_t *c)
{
    if (c->rate) {
        esp_ae_rate_cvt_close(c->rate);
        c->rate = NULL;
    }
    if (c->rate_second) {
        esp_ae_rate_cvt_close(c->rate_second);
        c->rate_second = NULL;
    }
    if (c->channels) {
        esp_ae_ch_cvt_close(c->channels);
        c->channels = NULL;
    }
    if (c->bits) {
        esp_ae_bit_cvt_close(c->bits);
        c->bits = NULL;
    }
    free(c->work[0]);
    c->work[0] = NULL;
    free(c->work[1]);
    c->work[1] = NULL;
    c->work_bytes = 0;
    c->open = false;
    c->bypass = false;
}

static esp_err_t cvt_configure(pipe_cvt_t *c, const audio_playback_format_t *src, const audio_playback_format_t *dst)
{
    if (c->open && fmt_equal(&c->src, src) && fmt_equal(&c->dst, dst)) {
        return ESP_OK;
    }
    cvt_close(c);
    c->src = *src;
    c->dst = *dst;
    if (src->sample_rate < 8000 || dst->sample_rate < 8000 ||
            src->channels < 1 || src->channels > 2 || dst->channels < 1 || dst->channels > 2 ||
            (src->bits != 16 && src->bits != 32) || (dst->bits != 16 && dst->bits != 32)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (fmt_equal(src, dst)) {
        c->bypass = true;
        c->open = true;
        return ESP_OK;
    }

    esp_ae_err_t err = ESP_AE_ERR_OK;
    if (src->sample_rate != dst->sample_rate) {
        esp_ae_rate_cvt_cfg_t cfg = {
            .src_rate = src->sample_rate,
            .dest_rate = dst->sample_rate,
            .channel = src->channels,
            .bits_per_sample = src->bits,
            .complexity = AUDIO_PIPE_RATE_COMPLEXITY,
            .perf_type = ESP_AE_RATE_CVT_PERF_TYPE_MEMORY,
        };
        err = esp_ae_rate_cvt_open(&cfg, &c->rate);
        bool cross_48k = (src->sample_rate < AUDIO_PIPE_RATE_INTERMEDIATE && dst->sample_rate > AUDIO_PIPE_RATE_INTERMEDIATE) ||
                         (src->sample_rate > AUDIO_PIPE_RATE_INTERMEDIATE && dst->sample_rate < AUDIO_PIPE_RATE_INTERMEDIATE);
        if ((err == ESP_AE_ERR_MEM_LACK || err == ESP_AE_ERR_NOT_SUPPORT) && cross_48k) {
            if (c->rate) {
                esp_ae_rate_cvt_close(c->rate);
                c->rate = NULL;
            }
            cfg.dest_rate = AUDIO_PIPE_RATE_INTERMEDIATE;
            err = esp_ae_rate_cvt_open(&cfg, &c->rate);
            if (err == ESP_AE_ERR_OK) {
                cfg.src_rate = AUDIO_PIPE_RATE_INTERMEDIATE;
                cfg.dest_rate = dst->sample_rate;
                err = esp_ae_rate_cvt_open(&cfg, &c->rate_second);
            }
        }
    }
    if (err == ESP_AE_ERR_OK && src->channels != dst->channels) {
        esp_ae_ch_cvt_cfg_t cfg = {
            .sample_rate = dst->sample_rate,
            .src_ch = src->channels,
            .dest_ch = dst->channels,
            .bits_per_sample = src->bits,
        };
        err = esp_ae_ch_cvt_open(&cfg, &c->channels);
    }
    if (err == ESP_AE_ERR_OK && src->bits != dst->bits) {
        esp_ae_bit_cvt_cfg_t cfg = {
            .sample_rate = dst->sample_rate,
            .channel = dst->channels,
            .src_bits = src->bits,
            .dest_bits = dst->bits,
        };
        err = esp_ae_bit_cvt_open(&cfg, &c->bits);
    }
    if (err != ESP_AE_ERR_OK) {
        ESP_LOGE(TAG, "Converter open failed (%d): %u/%u/%u -> %u/%u/%u",
                 err, (unsigned)src->sample_rate, src->channels, src->bits,
                 (unsigned)dst->sample_rate, dst->channels, dst->bits);
        cvt_close(c);
        return err == ESP_AE_ERR_MEM_LACK ? ESP_ERR_NO_MEM : ESP_ERR_NOT_SUPPORTED;
    }
    c->open = true;
    return ESP_OK;
}

static esp_err_t cvt_process(pipe_cvt_t *c, const uint8_t *in, uint32_t in_bytes,
                             const uint8_t **out_buf, size_t *out_bytes)
{
    if (c->bypass) {
        *out_buf = in;
        *out_bytes = in_bytes;
        return ESP_OK;
    }
    uint32_t src_fb = (uint32_t)frame_bytes(&c->src);
    uint32_t in_frames = in_bytes / src_fb;
    if (in_frames == 0) {
        *out_buf = in;
        *out_bytes = 0;
        return ESP_OK;
    }

    uint32_t rate_frames = in_frames;
    if (c->rate) {
        if (esp_ae_rate_cvt_get_max_out_sample_num(c->rate, in_frames, &rate_frames) != ESP_AE_ERR_OK) {
            return ESP_FAIL;
        }
        if (c->rate_second &&
                esp_ae_rate_cvt_get_max_out_sample_num(c->rate_second, rate_frames, &rate_frames) != ESP_AE_ERR_OK) {
            return ESP_FAIL;
        }
    }
    uint32_t max_frames = in_frames > rate_frames ? in_frames : rate_frames;
    size_t max_ch = c->src.channels > c->dst.channels ? c->src.channels : c->dst.channels;
    size_t max_sb = (c->src.bits > c->dst.bits ? c->src.bits : c->dst.bits) / 8U;
    size_t need = (size_t)max_frames * max_ch * max_sb;
    if (need > c->work_bytes) {
        uint8_t *w0 = pipe_work_alloc(need);
        uint8_t *w1 = pipe_work_alloc(need);
        if (!w0 || !w1) {
            free(w0);
            free(w1);
            return ESP_ERR_NO_MEM;
        }
        free(c->work[0]);
        free(c->work[1]);
        c->work[0] = w0;
        c->work[1] = w1;
        c->work_bytes = need;
    }

    memcpy(c->work[0], in, in_bytes);
    uint8_t *cur = c->work[0];
    uint8_t *nxt = c->work[1];
    uint32_t frames = in_frames;
    esp_ae_err_t err = ESP_AE_ERR_OK;

    if (c->rate) {
        uint32_t out_n = max_frames;
        err = esp_ae_rate_cvt_process(c->rate, cur, frames, nxt, &out_n);
        frames = out_n;
        uint8_t *tmp = cur;
        cur = nxt;
        nxt = tmp;
    }
    if (err == ESP_AE_ERR_OK && c->rate_second) {
        uint32_t out_n = max_frames;
        err = esp_ae_rate_cvt_process(c->rate_second, cur, frames, nxt, &out_n);
        frames = out_n;
        uint8_t *tmp = cur;
        cur = nxt;
        nxt = tmp;
    }
    if (err == ESP_AE_ERR_OK && frames && c->channels) {
        err = esp_ae_ch_cvt_process(c->channels, frames, cur, nxt);
        uint8_t *tmp = cur;
        cur = nxt;
        nxt = tmp;
    }
    if (err == ESP_AE_ERR_OK && frames && c->bits) {
        err = esp_ae_bit_cvt_process(c->bits, frames, cur, nxt);
        cur = nxt;
    }
    if (err != ESP_AE_ERR_OK) {
        return ESP_FAIL;
    }
    *out_buf = cur;
    *out_bytes = (size_t)frames * frame_bytes(&c->dst);
    return ESP_OK;
}

static esp_audio_type_t map_codec_type(esp_extractor_format_t fmt)
{
    switch (fmt) {
    case ESP_EXTRACTOR_AUDIO_FORMAT_MP3:
        return ESP_AUDIO_TYPE_MP3;
    case ESP_EXTRACTOR_AUDIO_FORMAT_AAC:
        return ESP_AUDIO_TYPE_AAC;
    case ESP_EXTRACTOR_AUDIO_FORMAT_PCM:
        return ESP_AUDIO_TYPE_PCM;
    case ESP_EXTRACTOR_AUDIO_FORMAT_FLAC:
        return ESP_AUDIO_TYPE_FLAC;
    case ESP_EXTRACTOR_AUDIO_FORMAT_OPUS:
        return ESP_AUDIO_TYPE_OPUS;
    case ESP_EXTRACTOR_AUDIO_FORMAT_ADPCM:
        return ESP_AUDIO_TYPE_ADPCM;
    case ESP_EXTRACTOR_AUDIO_FORMAT_AMRNB:
        return ESP_AUDIO_TYPE_AMRNB;
    case ESP_EXTRACTOR_AUDIO_FORMAT_AMRWB:
        return ESP_AUDIO_TYPE_AMRWB;
    case ESP_EXTRACTOR_AUDIO_FORMAT_G711A:
        return ESP_AUDIO_TYPE_G711A;
    case ESP_EXTRACTOR_AUDIO_FORMAT_G711U:
        return ESP_AUDIO_TYPE_G711U;
    case ESP_EXTRACTOR_AUDIO_FORMAT_ALAC:
        return ESP_AUDIO_TYPE_ALAC;
    case ESP_EXTRACTOR_AUDIO_FORMAT_VORBIS:
        return ESP_AUDIO_TYPE_VORBIS;
    default:
        return ESP_AUDIO_TYPE_UNSUPPORT;
    }
}

static esp_err_t open_decoder_for_stream(audio_pipeline_t *pipe, const esp_extractor_stream_info_t *info,
                                         const uint8_t *first_frame, size_t first_len)
{
    esp_audio_type_t dec_type = map_codec_type(info->audio_info.format);
    if (dec_type == ESP_AUDIO_TYPE_UNSUPPORT || esp_audio_dec_check_audio_type(dec_type) != ESP_AUDIO_ERR_OK) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    uint8_t bits = info->audio_info.bits_per_sample ? info->audio_info.bits_per_sample : 16;
    union {
        esp_aac_dec_cfg_t aac;
        esp_pcm_dec_cfg_t pcm;
        esp_opus_dec_cfg_t opus;
        esp_adpcm_dec_cfg_t adpcm;
        esp_g711_dec_cfg_t g711;
        esp_alac_dec_cfg_t alac;
        esp_vorbis_dec_cfg_t vorbis;
    } sub = {0};

    esp_audio_dec_cfg_t cfg = {.type = dec_type};
    switch (dec_type) {
    case ESP_AUDIO_TYPE_AAC: {
        bool has_adts = first_len >= 7 && first_frame[0] == 0xFF && (first_frame[1] & 0xF0) == 0xF0;
        sub.aac = (esp_aac_dec_cfg_t) {
            .sample_rate = (int32_t)info->audio_info.sample_rate,
            .channel = info->audio_info.channel,
            .bits_per_sample = bits,
            .no_adts_header = !has_adts,
            .aac_plus_enable = true,
        };
        cfg.cfg = &sub.aac;
        cfg.cfg_sz = sizeof(sub.aac);
        break;
    }
    case ESP_AUDIO_TYPE_PCM:
        sub.pcm = (esp_pcm_dec_cfg_t) {
            .sample_rate = (int32_t)info->audio_info.sample_rate,
            .channel = info->audio_info.channel,
            .bits_per_sample = bits,
        };
        cfg.cfg = &sub.pcm;
        cfg.cfg_sz = sizeof(sub.pcm);
        break;
    case ESP_AUDIO_TYPE_OPUS:
        sub.opus = (esp_opus_dec_cfg_t) {
            .sample_rate = info->audio_info.sample_rate,
            .channel = info->audio_info.channel,
            .frame_duration = ESP_OPUS_DEC_FRAME_DURATION_INVALID,
            .self_delimited = false,
        };
        cfg.cfg = &sub.opus;
        cfg.cfg_sz = sizeof(sub.opus);
        break;
    case ESP_AUDIO_TYPE_ADPCM:
        sub.adpcm = (esp_adpcm_dec_cfg_t) {
            .sample_rate = info->audio_info.sample_rate,
            .channel = info->audio_info.channel,
            .bits_per_sample = bits,
        };
        cfg.cfg = &sub.adpcm;
        cfg.cfg_sz = sizeof(sub.adpcm);
        break;
    case ESP_AUDIO_TYPE_G711A:
    case ESP_AUDIO_TYPE_G711U:
        sub.g711 = (esp_g711_dec_cfg_t) {
            .channel = info->audio_info.channel
        };
        cfg.cfg = &sub.g711;
        cfg.cfg_sz = sizeof(sub.g711);
        break;
    case ESP_AUDIO_TYPE_ALAC:
        sub.alac = (esp_alac_dec_cfg_t) {
            .codec_spec_info = info->spec_info,
            .spec_info_len = info->spec_info_len,
        };
        cfg.cfg = &sub.alac;
        cfg.cfg_sz = sizeof(sub.alac);
        break;
    case ESP_AUDIO_TYPE_VORBIS:
        if (!info->spec_info || info->spec_info_len < sizeof(esp_vorbis_dec_cfg_t)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        memcpy(&sub.vorbis, info->spec_info, sizeof(sub.vorbis));
        cfg.cfg = &sub.vorbis;
        cfg.cfg_sz = sizeof(sub.vorbis);
        break;
    default:
        break;
    }

    esp_audio_err_t derr = esp_audio_dec_open(&cfg, &pipe->decoder);
    if (derr == ESP_AUDIO_ERR_MEM_LACK) {
        return ESP_ERR_NO_MEM;
    }
    if (derr == ESP_AUDIO_ERR_NOT_SUPPORT) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return derr == ESP_AUDIO_ERR_OK ? ESP_OK : ESP_FAIL;
}

static esp_err_t peek_first_frame(audio_pipeline_t *pipe)
{
    while (!atomic_load(&pipe->src->aborted)) {
        esp_extractor_frame_info_t frame = {0};
        esp_extractor_err_t r = esp_extractor_read_frame(pipe->extractor, &frame);
        if (r == ESP_EXTRACTOR_ERR_WAITING_OUTPUT) {
            vTaskDelay(pdMS_TO_TICKS(AUDIO_PIPE_WAIT_OUTPUT_MS));
            continue;
        }
        if (r == ESP_EXTRACTOR_ERR_EOS) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (r != ESP_EXTRACTOR_ERR_OK) {
            return pipe->src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? pipe->src->error_code : ESP_FAIL;
        }
        if (frame.frame_size > 0 && frame.frame_buffer) {
            if (frame.frame_size > pipe->peek_cap) {
                uint8_t *grown = realloc(pipe->peek_buf, frame.frame_size);
                if (!grown) {
                    (void)esp_extractor_release_frame(pipe->extractor, &frame);
                    return ESP_ERR_NO_MEM;
                }
                pipe->peek_buf = grown;
                pipe->peek_cap = frame.frame_size;
            }
            memcpy(pipe->peek_buf, frame.frame_buffer, frame.frame_size);
            pipe->peek_len = frame.frame_size;
            pipe->peek_pts = frame.pts;
            pipe->peek_eos = EXTRACTOR_IS_EOS(frame.frame_flag);
            pipe->has_peek = true;
            (void)esp_extractor_release_frame(pipe->extractor, &frame);
            return ESP_OK;
        }
        bool is_eos = EXTRACTOR_IS_EOS(frame.frame_flag);
        (void)esp_extractor_release_frame(pipe->extractor, &frame);
        if (is_eos) {
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    return ESP_ERR_INVALID_STATE;
}

esp_err_t audio_pipeline_create(const audio_playback_format_t *out_fmt, audio_pipeline_t **out)
{
    if (!out_fmt || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    audio_pipeline_t *pipe = calloc(1, sizeof(*pipe));
    if (!pipe) {
        return ESP_ERR_NO_MEM;
    }
    pipe->out_fmt = *out_fmt;
    pipe->dec_cap = AUDIO_PIPE_INIT_PCM_BYTES;
    pipe->dec_buf = pipe_work_alloc(pipe->dec_cap);
    if (!pipe->dec_buf) {
        free(pipe);
        return ESP_ERR_NO_MEM;
    }
    *out = pipe;
    return ESP_OK;
}

void audio_pipeline_close(audio_pipeline_t *pipe)
{
    if (!pipe) {
        return;
    }
    cvt_close(&pipe->cvt);
    if (pipe->decoder) {
        esp_audio_dec_close(pipe->decoder);
        pipe->decoder = NULL;
    }
    if (pipe->extractor) {
        esp_extractor_close(pipe->extractor);
        pipe->extractor = NULL;
    }
    if (pipe->src) {
        pipe->src->ops->close(pipe->src);
        pipe->src = NULL;
    }
    pipe->has_peek = false;
    pipe->peek_len = 0;
    pipe->eof_pending = false;
    pipe->decoded_frames = 0;
    pipe->has_packet_pts = false;
    pipe->last_packet_pts = 0;
}

void audio_pipeline_destroy(audio_pipeline_t *pipe)
{
    if (!pipe) {
        return;
    }
    audio_pipeline_close(pipe);
    free(pipe->dec_buf);
    pipe->dec_buf = NULL;
    free(pipe->peek_buf);
    pipe->peek_buf = NULL;
    free(pipe);
}

esp_err_t audio_pipeline_open(audio_pipeline_t *pipe, audio_source_t *src, int64_t start_ms,
                              audio_playback_format_t *out_src_fmt, uint32_t *out_bitrate,
                              int64_t *out_duration_ms, audio_playback_error_t *out_err_kind)
{
    if (!pipe || !src || start_ms < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    audio_pipeline_close(pipe);
    pipe->src = src;
    pipe->position_ms = start_ms;

    esp_err_t err = src->ops->open(src, 0);
    if (err != ESP_OK) {
        if (out_err_kind) {
            *out_err_kind = src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? src->error_kind : AUDIO_PLAYBACK_ERR_IO;
        }
        pipe->src = NULL;
        return err;
    }

    uint64_t total_size = src->ops->size ? src->ops->size(src) : 0;
    /* Unbounded live streams have total_size == 0 and cannot seek. */
    esp_extractor_config_t ext_cfg = {
        .extract_mask = ESP_EXTRACT_MASK_AUDIO,
        .in_read_cb = ext_read_cb,
        .in_seek_cb = total_size > 0 ? ext_seek_cb : NULL,
        .in_size_cb = ext_size_cb,
        .in_ctx = src,
        .out_pool_size = AUDIO_PIPE_POOL_SIZE,
        .out_align = AUDIO_PIPE_POOL_ALIGN,
    };
    if (esp_extractor_open(&ext_cfg, &pipe->extractor) != ESP_EXTRACTOR_ERR_OK) {
        ESP_LOGW(TAG, "esp_extractor_open failed");
        audio_pipeline_close(pipe);
        if (out_err_kind) {
            *out_err_kind = AUDIO_PLAYBACK_ERR_IO;
        }
        return ESP_ERR_NO_MEM;
    }

    esp_extractor_err_t xerr = esp_extractor_parse_stream(pipe->extractor);
    if (xerr != ESP_EXTRACTOR_ERR_OK) {
        audio_playback_error_t kind = src->error_kind != AUDIO_PLAYBACK_ERR_NONE
                                      ? src->error_kind
                                      : ((xerr == ESP_EXTRACTOR_ERR_NOT_SUPPORTED || xerr == ESP_EXTRACTOR_ERR_WRONG_HEADER)
                                         ? AUDIO_PLAYBACK_ERR_UNSUPPORTED : AUDIO_PLAYBACK_ERR_IO);
        esp_err_t ret = src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? src->error_code
                        : (kind == AUDIO_PLAYBACK_ERR_UNSUPPORTED ? ESP_ERR_NOT_SUPPORTED : ESP_FAIL);
        ESP_LOGW(TAG, "parse_stream failed: xerr=%d ret=%s", (int)xerr, esp_err_to_name(ret));
        audio_pipeline_close(pipe);
        if (out_err_kind) {
            *out_err_kind = kind;
        }
        return ret;
    }

    uint16_t audio_num = 0;
    esp_extractor_stream_info_t info = {0};
    if (esp_extractor_get_stream_num(pipe->extractor, ESP_EXTRACTOR_STREAM_TYPE_AUDIO, &audio_num) != ESP_EXTRACTOR_ERR_OK ||
            audio_num == 0 ||
            esp_extractor_get_stream_info(pipe->extractor, ESP_EXTRACTOR_STREAM_TYPE_AUDIO, 0, &info) != ESP_EXTRACTOR_ERR_OK) {
        ESP_LOGW(TAG, "get_stream_info failed: audio_num=%u", (unsigned)audio_num);
        audio_pipeline_close(pipe);
        if (out_err_kind) {
            *out_err_kind = AUDIO_PLAYBACK_ERR_UNSUPPORTED;
        }
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (start_ms > 0) {
        esp_extractor_err_t serr = esp_extractor_seek(pipe->extractor, (uint32_t)start_ms);
        if (serr != ESP_EXTRACTOR_ERR_OK) {
            audio_playback_error_t kind = src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? src->error_kind : AUDIO_PLAYBACK_ERR_IO;
            esp_err_t ret = src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? src->error_code : ESP_ERR_NOT_SUPPORTED;
            audio_pipeline_close(pipe);
            if (out_err_kind) {
                *out_err_kind = kind;
            }
            return ret;
        }
    }

    err = peek_first_frame(pipe);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "peek_first_frame failed: %s", esp_err_to_name(err));
        audio_playback_error_t kind = src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? src->error_kind
                                      : (err == ESP_ERR_NOT_SUPPORTED ? AUDIO_PLAYBACK_ERR_UNSUPPORTED : AUDIO_PLAYBACK_ERR_IO);
        audio_pipeline_close(pipe);
        if (out_err_kind) {
            *out_err_kind = kind;
        }
        return err;
    }

    err = open_decoder_for_stream(pipe, &info, pipe->peek_buf, pipe->peek_len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open_decoder failed: fmt=%d err=%s", (int)info.audio_info.format, esp_err_to_name(err));
        audio_pipeline_close(pipe);
        if (out_err_kind) {
            *out_err_kind = err == ESP_ERR_NOT_SUPPORTED ? AUDIO_PLAYBACK_ERR_UNSUPPORTED : AUDIO_PLAYBACK_ERR_IO;
        }
        return err;
    }

    pipe->src_fmt = (audio_playback_format_t) {
        .sample_rate = info.audio_info.sample_rate,
        .channels = info.audio_info.channel,
        .bits = info.audio_info.bits_per_sample ? info.audio_info.bits_per_sample : 16,
    };
    pipe->bitrate = info.bitrate;
    pipe->duration_ms = info.duration;

    if (out_src_fmt) {
        *out_src_fmt = pipe->src_fmt;
    }
    if (out_bitrate) {
        *out_bitrate = pipe->bitrate;
    }
    if (out_duration_ms) {
        *out_duration_ms = pipe->duration_ms;
    }
    return ESP_OK;
}

static esp_err_t emit_decoded_pcm(audio_pipeline_t *pipe, size_t pcm_bytes,
                                  audio_pipeline_pcm_cb_t on_pcm, audio_pipeline_info_cb_t on_info, void *ctx)
{
    esp_audio_dec_info_t dec_info = {0};
    audio_playback_format_t actual = pipe->src_fmt;
    uint32_t bitrate = pipe->bitrate;
    bool notify_info = false;
    if (esp_audio_dec_get_info(pipe->decoder, &dec_info) == ESP_AUDIO_ERR_OK && dec_info.sample_rate > 0) {
        actual = (audio_playback_format_t) {
            .sample_rate = dec_info.sample_rate,
            .channels = dec_info.channel ? dec_info.channel : pipe->src_fmt.channels,
            .bits = dec_info.bits_per_sample ? dec_info.bits_per_sample : 16,
        };
        if (dec_info.bitrate > 0) {
            bitrate = dec_info.bitrate;
        }
        if (!pipe->cvt.open || !fmt_equal(&actual, &pipe->src_fmt) || bitrate != pipe->bitrate) {
            pipe->src_fmt = actual;
            pipe->bitrate = bitrate;
            notify_info = true;
        }
    }

    esp_err_t err = cvt_configure(&pipe->cvt, &actual, &pipe->out_fmt);
    if (err != ESP_OK) {
        return err;
    }
    if (notify_info && on_info) {
        on_info(&pipe->src_fmt, pipe->bitrate, pipe->duration_ms, ctx);
    }

    const uint8_t *out_buf = NULL;
    size_t out_bytes = 0;
    err = cvt_process(&pipe->cvt, pipe->dec_buf, (uint32_t)pcm_bytes, &out_buf, &out_bytes);
    if (err != ESP_OK) {
        return err;
    }

    size_t sb = frame_bytes(&actual);
    if (sb > 0 && actual.sample_rate > 0) {
        uint64_t frames = pcm_bytes / sb;
        pipe->decoded_frames += frames;
        if (!pipe->has_packet_pts || pipe->last_packet_pts == 0) {
            pipe->position_ms += (int64_t)((frames * 1000ULL) / actual.sample_rate);
        }
    }

    if (out_bytes > 0 && on_pcm) {
        return on_pcm(out_buf, out_bytes, ctx);
    }
    return ESP_OK;
}

static esp_err_t decode_encoded_packet(audio_pipeline_t *pipe, uint8_t *buf, uint32_t len, uint32_t pts,
                                       audio_pipeline_pcm_cb_t on_pcm, audio_pipeline_info_cb_t on_info, void *ctx)
{
    if (pts > 0) {
        pipe->position_ms = (int64_t)pts;
        pipe->last_packet_pts = pts;
        pipe->has_packet_pts = true;
    }

    esp_audio_dec_in_raw_t raw = {.buffer = buf, .len = len};
    while (raw.len > 0 && !atomic_load(&pipe->src->aborted)) {
        esp_audio_dec_out_frame_t out = {.buffer = pipe->dec_buf, .len = (uint32_t)pipe->dec_cap};
        esp_audio_err_t derr = esp_audio_dec_process(pipe->decoder, &raw, &out);
        if (derr == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && out.needed_size > pipe->dec_cap) {
            uint8_t *grown = pipe_work_alloc(out.needed_size);
            if (!grown) {
                return ESP_ERR_NO_MEM;
            }
            free(pipe->dec_buf);
            pipe->dec_buf = grown;
            pipe->dec_cap = out.needed_size;
            continue;
        }
        if (derr == ESP_AUDIO_ERR_DATA_LACK) {
            break;
        }
        if (derr != ESP_AUDIO_ERR_OK) {
            ESP_LOGW(TAG, "Decode failed: %d", derr);
            return derr == ESP_AUDIO_ERR_MEM_LACK ? ESP_ERR_NO_MEM : ESP_FAIL;
        }
        raw.buffer += raw.consumed;
        raw.len -= raw.consumed;
        if (out.decoded_size > 0) {
            esp_err_t err = emit_decoded_pcm(pipe, out.decoded_size, on_pcm, on_info, ctx);
            if (err != ESP_OK) {
                return err;
            }
        }
        if (raw.consumed == 0) {
            break;
        }
    }
    return atomic_load(&pipe->src->aborted) ? ESP_ERR_INVALID_STATE : ESP_OK;
}

esp_err_t audio_pipeline_step(audio_pipeline_t *pipe,
                              audio_pipeline_pcm_cb_t on_pcm,
                              audio_pipeline_info_cb_t on_info,
                              void *ctx,
                              bool *out_eos,
                              int64_t *out_position_ms,
                              audio_playback_error_t *out_err_kind)
{
    if (!pipe || !pipe->extractor || !pipe->decoder || !out_eos) {
        return ESP_ERR_INVALID_STATE;
    }
    *out_eos = false;

    if (pipe->eof_pending) {
        *out_eos = true;
        return ESP_OK;
    }

    if (pipe->has_peek) {
        pipe->has_peek = false;
        pipe->eof_pending = pipe->peek_eos;
        esp_err_t err = decode_encoded_packet(pipe, pipe->peek_buf, (uint32_t)pipe->peek_len, pipe->peek_pts,
                                              on_pcm, on_info, ctx);
        if (out_position_ms) {
            *out_position_ms = pipe->position_ms;
        }
        if (err != ESP_OK && out_err_kind) {
            *out_err_kind = pipe->src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? pipe->src->error_kind : AUDIO_PLAYBACK_ERR_IO;
        }
        if (err == ESP_OK && pipe->eof_pending) {
            *out_eos = true;
        }
        return err;
    }

    while (!atomic_load(&pipe->src->aborted)) {
        esp_extractor_frame_info_t frame = {0};
        esp_extractor_err_t r = esp_extractor_read_frame(pipe->extractor, &frame);
        if (r == ESP_EXTRACTOR_ERR_WAITING_OUTPUT) {
            vTaskDelay(pdMS_TO_TICKS(AUDIO_PIPE_WAIT_OUTPUT_MS));
            continue;
        }
        if (r == ESP_EXTRACTOR_ERR_EOS) {
            *out_eos = true;
            return ESP_OK;
        }
        if (r != ESP_EXTRACTOR_ERR_OK) {
            if (out_err_kind) {
                *out_err_kind = pipe->src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? pipe->src->error_kind : AUDIO_PLAYBACK_ERR_IO;
            }
            return pipe->src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? pipe->src->error_code : ESP_FAIL;
        }
        if (frame.frame_size > 0 && frame.frame_buffer) {
            bool is_eos = EXTRACTOR_IS_EOS(frame.frame_flag);
            esp_err_t err = decode_encoded_packet(pipe, frame.frame_buffer, frame.frame_size, frame.pts,
                                                  on_pcm, on_info, ctx);
            (void)esp_extractor_release_frame(pipe->extractor, &frame);
            if (out_position_ms) {
                *out_position_ms = pipe->position_ms;
            }
            if (err != ESP_OK && out_err_kind) {
                *out_err_kind = pipe->src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? pipe->src->error_kind : AUDIO_PLAYBACK_ERR_IO;
            }
            if (err == ESP_OK && is_eos) {
                *out_eos = true;
            }
            return err;
        }
        bool is_eos = EXTRACTOR_IS_EOS(frame.frame_flag);
        (void)esp_extractor_release_frame(pipe->extractor, &frame);
        if (is_eos) {
            *out_eos = true;
            return ESP_OK;
        }
    }

    if (out_err_kind) {
        *out_err_kind = AUDIO_PLAYBACK_ERR_CANCELLED;
    }
    return ESP_ERR_INVALID_STATE;
}

esp_err_t audio_pipeline_seek(audio_pipeline_t *pipe, int64_t position_ms)
{
    if (!pipe || !pipe->extractor || !pipe->decoder || position_ms < 0) {
        return ESP_ERR_INVALID_STATE;
    }
    pipe->has_peek = false;
    pipe->eof_pending = false;
    pipe->decoded_frames = 0;
    pipe->has_packet_pts = false;
    pipe->last_packet_pts = 0;

    if (esp_extractor_seek(pipe->extractor, (uint32_t)position_ms) != ESP_EXTRACTOR_ERR_OK) {
        return ESP_FAIL;
    }
    (void)esp_audio_dec_reset(pipe->decoder);
    pipe->position_ms = position_ms;
    return ESP_OK;
}
