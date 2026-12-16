/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* audio_mixer — see include/audio_mixer.h. */

#include "audio_mixer.h"

#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include "sdkconfig.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

#include "esp_ae_mixer.h"
#include "esp_board_manager.h"
#include "esp_codec_dev.h"
#include "esp_err.h"
#include "esp_log.h"

#include "dev_audio_codec.h"
#include "audio_memory.h"

static const char *TAG = "audio_mixer";

#define AUDIO_MIXER_TASK_PRIO         10
#define AUDIO_MIXER_TASK_STACK        4096
#define AUDIO_MIXER_TRACK_COUNT       (1 + CONFIG_AUDIO_MIXER_APP_TRACK_NUM)
#define AUDIO_MIXER_FLUSH_TIMEOUT_MS  5000
#define AUDIO_MIXER_CODEC_DEVICE_NAME "audio_dac"
#define AUDIO_MIXER_RING_FRAMES       8
/* Cap on how long a producer will block if the mixer task stalls. */
#define AUDIO_MIXER_WRITE_TIMEOUT_MS  500
#define AUDIO_MIXER_IO_RETRY_MS        5
/* |sample| below this counts as silence (s16 only). */
#define AUDIO_MIXER_SILENCE_THRESHOLD 128

/* UAC virtual registers are optional and identify themselves by magic. */
#define AUDIO_MIXER_UAC_FORMAT_MAGIC_REG       0x7AC0
#define AUDIO_MIXER_UAC_FORMAT_SAMPLE_RATE_REG 0x7AC1
#define AUDIO_MIXER_UAC_FORMAT_CHANNELS_REG    0x7AC2
#define AUDIO_MIXER_UAC_FORMAT_BITS_REG        0x7AC3
#define AUDIO_MIXER_UAC_FORMAT_MAGIC_VALUE     0x55414346

struct audio_mixer_track {
    audio_mixer_track_role_t role;
    StreamBufferHandle_t     ring;
    SemaphoreHandle_t        io_mtx;
    char                    *owner_tag;
    bool                     open;
    bool                     streaming;
    bool                     in_flight;
    bool                     closing;
    size_t                   in_flight_bytes;
    uint32_t                 generation;
    uint32_t                 flight_generation;
    float                    gain;
    float                    current_gain;
    esp_err_t                last_error;
    audio_mixer_space_cb_t    space_cb;
    void                    *space_ctx;
    uint64_t                 consumed_frames;
    uint64_t                 missing_frames;
    struct audio_mixer_t    *parent;
};

struct audio_mixer_t {
    audio_mixer_config_t       cfg;
    dev_audio_codec_handles_t *codec_handles;
    esp_codec_dev_handle_t     codec_dev;

    esp_ae_mixer_handle_t      ae_mixer;
    esp_ae_mixer_info_t        src_info[AUDIO_MIXER_TRACK_COUNT];

    size_t                     bytes_per_frame;
    uint32_t                   samples_per_frame;
    size_t                     frame_bytes;

    uint8_t                   *scratch[AUDIO_MIXER_TRACK_COUNT];
    uint8_t                   *scratch_out;

    struct audio_mixer_track   tracks[AUDIO_MIXER_TRACK_COUNT];

    bool                       app_ducked;
    bool                       output_muted;
    uint32_t                   silence_ms_accum;

    SemaphoreHandle_t          mtx;
    SemaphoreHandle_t          task_done;
    TaskHandle_t               task;
    _Atomic bool               running;
};

static bool mixer_config_valid(const audio_mixer_config_t *cfg)
{
    return cfg->sample_rate && cfg->channels && cfg->channels <= ESP_CODEC_DEV_MAX_BUS_SLOT &&
           (cfg->bits == 16 || cfg->bits == 32) && cfg->frame_ms && cfg->duck_release_ms &&
           isfinite(cfg->system_full_gain) && cfg->system_full_gain >= 0 &&
           isfinite(cfg->app_full_gain) && cfg->app_full_gain >= 0 &&
           isfinite(cfg->app_ducked_gain) && cfg->app_ducked_gain >= 0 && cfg->output_volume >= 0 && cfg->output_volume <= 100;
}

static esp_err_t mixer_apply_uac_format(struct audio_mixer_t *m)
{
    int magic = 0;
    int ret = esp_codec_dev_read_reg(m->codec_dev, AUDIO_MIXER_UAC_FORMAT_MAGIC_REG, &magic);
    if (ret != ESP_CODEC_DEV_OK || magic != AUDIO_MIXER_UAC_FORMAT_MAGIC_VALUE) {
        return ESP_OK;
    }

    int sample_rate = 0;
    int channels = 0;
    int bits = 0;
    ret = esp_codec_dev_read_reg(m->codec_dev, AUDIO_MIXER_UAC_FORMAT_SAMPLE_RATE_REG, &sample_rate);
    if (ret == ESP_CODEC_DEV_OK) {
        ret = esp_codec_dev_read_reg(m->codec_dev, AUDIO_MIXER_UAC_FORMAT_CHANNELS_REG, &channels);
    }
    if (ret == ESP_CODEC_DEV_OK) {
        ret = esp_codec_dev_read_reg(m->codec_dev, AUDIO_MIXER_UAC_FORMAT_BITS_REG, &bits);
    }
    if (ret != ESP_CODEC_DEV_OK || sample_rate <= 0 || channels <= 0 ||
            channels > ESP_CODEC_DEV_MAX_BUS_SLOT || (bits != 16 && bits != 32)) {
        ESP_LOGE(TAG, "invalid UAC format ret=%d rate=%d ch=%d bits=%d", ret, sample_rate, channels, bits);
        return ESP_ERR_INVALID_STATE;
    }

    m->cfg.sample_rate = (uint32_t)sample_rate;
    m->cfg.channels = (uint8_t)channels;
    m->cfg.bits = (uint8_t)bits;
    ESP_LOGI(TAG, "using UAC format rate=%d ch=%d bits=%d", sample_rate, channels, bits);
    return ESP_OK;
}

static void mixer_delete_ring(struct audio_mixer_track *track)
{
    if (!track || !track->ring) {
        return;
    }
    audio_mem_stream_buffer_delete(track->ring);
    track->ring = NULL;
}

static bool frame_has_nonsilence_s16(const int16_t *pcm, uint32_t samples)
{
    for (uint32_t i = 0; i < samples; ++i) {
        int16_t v = pcm[i];
        int32_t abs_v = v < 0 ? -(int32_t)v : (int32_t)v;
        if (abs_v > AUDIO_MIXER_SILENCE_THRESHOLD) {
            return true;
        }
    }
    return false;
}

static bool frame_has_nonsilence(const void *pcm, size_t bytes, uint8_t bits)
{
    /* Non-16-bit is conservatively reported as non-silent, biasing ducking
     * to be more aggressive rather than missing a system prompt. */
    if (bits == 16) {
        return frame_has_nonsilence_s16((const int16_t *)pcm, (uint32_t)(bytes / sizeof(int16_t)));
    }
    return true;
}

/* Zero-fills tail when the ring has fewer than frame_bytes ready. */
static bool mixer_drain_track(struct audio_mixer_t *m, size_t index, uint8_t *scratch, size_t frame_bytes)
{
    struct audio_mixer_track *t = &m->tracks[index];
    size_t got = 0;
    xSemaphoreTake(t->io_mtx, portMAX_DELAY);
    if (t->open && t->ring != NULL) {
        got = xStreamBufferReceive(t->ring, scratch, frame_bytes, 0);
        if (t->streaming) {
            t->consumed_frames += frame_bytes / m->bytes_per_frame;
            t->missing_frames += (frame_bytes - got) / m->bytes_per_frame;
        }
    }
    t->in_flight = got > 0;
    t->in_flight_bytes = got;
    t->flight_generation = t->generation;
    float gain = t->current_gain;
    float target = t->gain;
    t->current_gain = target;
    if (got && t->space_cb) {
        t->space_cb(t->space_ctx);
    }
    xSemaphoreGive(t->io_mtx);
    /* Apply one ramp per PCM frame; both channels share the same gain. */
    if (gain != 1.0f || target != 1.0f) {
        size_t frames = got / m->bytes_per_frame;
        for (size_t f = 0; f < frames; ++f) {
            double scale = gain + (target - gain) * (double)(f + 1) / frames;
            for (size_t ch = 0; ch < m->cfg.channels; ++ch) {
                size_t at = f * m->cfg.channels + ch;
                if (m->cfg.bits == 16) {
                    double value = ((int16_t *)scratch)[at] * scale;
                    ((int16_t *)scratch)[at] = value >= INT16_MAX ? INT16_MAX : value <= INT16_MIN ? INT16_MIN : (int16_t)value;
                } else {
                    double value = ((int32_t *)scratch)[at] * scale;
                    ((int32_t *)scratch)[at] = value >= INT32_MAX ? INT32_MAX : value <= INT32_MIN ? INT32_MIN : (int32_t)value;
                }
            }
        }
    }
    if (got < frame_bytes) {
        memset(scratch + got, 0, frame_bytes - got);
    }
    return got > 0;
}

static void mixer_task(void *arg)
{
    struct audio_mixer_t *m = (struct audio_mixer_t *)arg;
    const uint32_t frame_ms = m->cfg.frame_ms;

    while (m->running) {
        bool sys_had_data = false;
        esp_ae_sample_t in_samples[AUDIO_MIXER_TRACK_COUNT];
        for (size_t i = 0; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
            bool had_data = mixer_drain_track(m, i, m->scratch[i], m->frame_bytes);
            if (i == 0) {
                sys_had_data = had_data;
            }
            in_samples[i] = m->scratch[i];
        }
        esp_ae_err_t aerr = esp_ae_mixer_process(m->ae_mixer, m->samples_per_frame, in_samples, m->scratch_out);
        int wret = aerr == ESP_AE_ERR_OK ? esp_codec_dev_write(m->codec_dev, m->scratch_out, (int)m->frame_bytes) : ESP_CODEC_DEV_DRV_ERR;
        if (wret != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "output failed: mixer=%d codec=%d", (int)aerr, wret);
        }
        for (size_t i = 0; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
            struct audio_mixer_track *t = &m->tracks[i];
            xSemaphoreTake(t->io_mtx, portMAX_DELAY);
            if (t->in_flight && t->flight_generation == t->generation && wret != ESP_CODEC_DEV_OK) {
                t->last_error = ESP_FAIL;
            }
            t->in_flight = false;
            t->in_flight_bytes = 0;
            if (t->space_cb) {
                t->space_cb(t->space_ctx);
            }
            xSemaphoreGive(t->io_mtx);
        }
        if (wret != ESP_CODEC_DEV_OK) {
            vTaskDelay(pdMS_TO_TICKS(frame_ms));
        }

        bool sys_nonsilent = sys_had_data && frame_has_nonsilence(m->scratch[0], m->frame_bytes, m->cfg.bits);
        if (sys_nonsilent) {
            m->silence_ms_accum = 0;
            if (!m->app_ducked) {
                m->app_ducked = true;
                for (size_t i = 1; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
                    if (esp_ae_mixer_set_mode(m->ae_mixer, i, ESP_AE_MIXER_MODE_FADE_UPWARD) != ESP_AE_ERR_OK) {
                        xSemaphoreTake(m->tracks[i].io_mtx, portMAX_DELAY);
                        if (m->tracks[i].open) {
                            m->tracks[i].last_error = ESP_FAIL;
                            if (m->tracks[i].space_cb) {
                                m->tracks[i].space_cb(m->tracks[i].space_ctx);
                            }
                        }
                        xSemaphoreGive(m->tracks[i].io_mtx);
                        ESP_LOGE(TAG, "ducking failed on track %u", (unsigned)i);
                    }
                }
            }
        } else {
            m->silence_ms_accum += frame_ms;
            if (m->app_ducked && m->silence_ms_accum >= m->cfg.duck_release_ms) {
                m->app_ducked = false;
                for (size_t i = 1; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
                    if (esp_ae_mixer_set_mode(m->ae_mixer, i, ESP_AE_MIXER_MODE_FADE_DOWNWARD) != ESP_AE_ERR_OK) {
                        xSemaphoreTake(m->tracks[i].io_mtx, portMAX_DELAY);
                        if (m->tracks[i].open) {
                            m->tracks[i].last_error = ESP_FAIL;
                            if (m->tracks[i].space_cb) {
                                m->tracks[i].space_cb(m->tracks[i].space_ctx);
                            }
                        }
                        xSemaphoreGive(m->tracks[i].io_mtx);
                        ESP_LOGE(TAG, "ducking failed on track %u", (unsigned)i);
                    }
                }
            }
        }
    }

    m->task = NULL;
    xSemaphoreGive(m->task_done);
    vTaskDelete(NULL);
}

static esp_err_t mixer_alloc_scratch(struct audio_mixer_t *m)
{
    for (size_t i = 0; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
        m->scratch[i] = audio_mem_aligned_alloc(16, m->frame_bytes);
        if (!m->scratch[i]) {
            return ESP_ERR_NO_MEM;
        }
    }
    m->scratch_out = audio_mem_aligned_alloc(16, m->frame_bytes);
    return m->scratch_out ? ESP_OK : ESP_ERR_NO_MEM;
}

static void mixer_free_scratch(struct audio_mixer_t *m)
{
    for (size_t i = 0; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
        audio_mem_free(m->scratch[i]);
        m->scratch[i] = NULL;
    }
    audio_mem_free(m->scratch_out);
    m->scratch_out = NULL;
}

static void mixer_free_all(struct audio_mixer_t *m)
{
    if (m == NULL) {
        return;
    }
    if (m->task != NULL) {
        m->task = NULL; /* task self-deletes when `running` goes false */
    }
    for (int i = 0; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
        mixer_delete_ring(&m->tracks[i]);
        if (m->tracks[i].io_mtx) {
            vSemaphoreDelete(m->tracks[i].io_mtx);
            m->tracks[i].io_mtx = NULL;
        }
        if (m->tracks[i].owner_tag) {
            free(m->tracks[i].owner_tag);
            m->tracks[i].owner_tag = NULL;
        }
        m->tracks[i].open = false;
    }
    mixer_free_scratch(m);
    if (m->ae_mixer) {
        esp_ae_mixer_close(m->ae_mixer);
        m->ae_mixer = NULL;
    }
    if (m->codec_dev) {
        esp_codec_dev_close(m->codec_dev);
        m->codec_dev = NULL;
    }
    if (m->mtx) {
        vSemaphoreDelete(m->mtx);
        m->mtx = NULL;
    }
    if (m->task_done) {
        vSemaphoreDelete(m->task_done);
        m->task_done = NULL;
    }
    free(m); m = NULL;
}

esp_err_t audio_mixer_start(const audio_mixer_config_t *config,
                            audio_mixer_handle_t *out_mixer)
{
    if (config == NULL || out_mixer == NULL || !mixer_config_valid(config)) {
        return ESP_ERR_INVALID_ARG;
    }

    struct audio_mixer_t *m = (struct audio_mixer_t *)calloc(1, sizeof(*m));
    if (m == NULL) {
        return ESP_ERR_NO_MEM;
    }
    m->cfg = *config;

    m->mtx = xSemaphoreCreateMutex();
    if (m->mtx == NULL) {
        mixer_free_all(m);
        return ESP_ERR_NO_MEM;
    }
    m->task_done = xSemaphoreCreateBinary();
    if (m->task_done == NULL) {
        mixer_free_all(m);
        return ESP_ERR_NO_MEM;
    }

    void *dev_handle = NULL;
    esp_err_t err = esp_board_manager_get_device_handle(AUDIO_MIXER_CODEC_DEVICE_NAME, &dev_handle);
    if (err != ESP_OK || dev_handle == NULL) {
        ESP_LOGE(TAG, "board device '%s' not found (err=0x%x)", AUDIO_MIXER_CODEC_DEVICE_NAME, (unsigned)err);
        mixer_free_all(m);
        return err == ESP_OK ? ESP_ERR_INVALID_STATE : err;
    }
    m->codec_handles = (dev_audio_codec_handles_t *)dev_handle;
    m->codec_dev = m->codec_handles->codec_dev;
    if (m->codec_dev == NULL) {
        ESP_LOGE(TAG, "board device '%s' has no codec_dev handle", AUDIO_MIXER_CODEC_DEVICE_NAME);
        mixer_free_all(m);
        return ESP_ERR_INVALID_STATE;
    }

    esp_codec_dev_sample_info_t fs = {
        .sample_rate      = m->cfg.sample_rate,
        .channel          = m->cfg.channels,
        .channel_mask     = (uint16_t)((1U << m->cfg.channels) - 1U),
        .bits_per_sample  = m->cfg.bits,
    };
    int cret = esp_codec_dev_open(m->codec_dev, &fs);
    if (cret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "codec_dev_open failed: %d", cret);
        /* Suppress double-close in cleanup. */
        m->codec_dev = NULL;
        mixer_free_all(m);
        return ESP_ERR_INVALID_STATE;
    }

    err = mixer_apply_uac_format(m);
    if (err != ESP_OK) {
        mixer_free_all(m);
        return err;
    }

    m->bytes_per_frame   = (size_t)m->cfg.channels * (m->cfg.bits / 8);
    uint64_t samples = (uint64_t)m->cfg.sample_rate * m->cfg.frame_ms / 1000;
    if (samples > INT_MAX / (m->bytes_per_frame * AUDIO_MIXER_RING_FRAMES)) {
        mixer_free_all(m);
        return ESP_ERR_INVALID_ARG;
    }
    m->samples_per_frame = samples;
    if (m->samples_per_frame == 0) {
        m->samples_per_frame = 1;
    }
    m->frame_bytes       = m->samples_per_frame * m->bytes_per_frame;
    if (m->frame_bytes == 0) {
        mixer_free_all(m);
        return ESP_ERR_INVALID_ARG;
    }

    /* Most codecs come out of _open muted; apply the initial DAC volume
     * before the mixer task starts writing. */
    cret = esp_codec_dev_set_out_vol(m->codec_dev, m->cfg.output_volume);
    if (cret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "set_out_vol=%d failed: %d", m->cfg.output_volume, cret);
    }

    /* The library squares weights; configuration gains describe linear amplitude. */
    m->src_info[0].weight1      = sqrtf(m->cfg.system_full_gain);
    m->src_info[0].weight2      = sqrtf(m->cfg.system_full_gain);
    m->src_info[0].transit_time = m->cfg.duck_release_ms;
    for (size_t i = 1; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
        m->src_info[i].weight1 = sqrtf(m->cfg.app_full_gain);
        m->src_info[i].weight2 = sqrtf(m->cfg.app_ducked_gain);
        m->src_info[i].transit_time = m->cfg.duck_release_ms;
    }

    esp_ae_mixer_cfg_t ae_cfg = {
        .sample_rate      = m->cfg.sample_rate,
        .channel          = m->cfg.channels,
        .bits_per_sample  = m->cfg.bits,
        .src_num          = AUDIO_MIXER_TRACK_COUNT,
        .src_info         = m->src_info,
    };
    esp_ae_err_t aerr = esp_ae_mixer_open(&ae_cfg, &m->ae_mixer);
    if (aerr != ESP_AE_ERR_OK || m->ae_mixer == NULL) {
        ESP_LOGE(TAG, "esp_ae_mixer_open failed: %d", (int)aerr);
        mixer_free_all(m);
        return ESP_ERR_INVALID_STATE;
    }

    for (int i = 0; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
        m->tracks[i].role = i == 0 ? AUDIO_MIXER_TRACK_SYSTEM : AUDIO_MIXER_TRACK_APP;
        m->tracks[i].parent = m;
        m->tracks[i].io_mtx = xSemaphoreCreateMutex();
        if (m->tracks[i].io_mtx == NULL) {
            mixer_free_all(m);
            return ESP_ERR_NO_MEM;
        }
        m->tracks[i].ring = audio_mem_stream_buffer_create(m->frame_bytes * AUDIO_MIXER_RING_FRAMES, 1);
        if (m->tracks[i].ring == NULL) {
            mixer_free_all(m);
            return ESP_ERR_NO_MEM;
        }
    }
    err = mixer_alloc_scratch(m);
    if (err != ESP_OK) {
        mixer_free_all(m);
        return err;
    }

    m->running = true;
    BaseType_t tres = xTaskCreate(mixer_task, "audio_mixer", AUDIO_MIXER_TASK_STACK, m, AUDIO_MIXER_TASK_PRIO, &m->task);
    if (tres != pdPASS) {
        m->running = false;
        m->task = NULL;
        mixer_free_all(m);
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "started device=%s rate=%" PRIu32 " ch=%u bits=%u frame_ms=%" PRIu32, AUDIO_MIXER_CODEC_DEVICE_NAME, m->cfg.sample_rate, (unsigned)m->cfg.channels, (unsigned)m->cfg.bits, m->cfg.frame_ms);
    *out_mixer = m;
    return ESP_OK;
}

esp_err_t audio_mixer_stop(audio_mixer_handle_t mixer)
{
    if (mixer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    mixer->running = false;
    xSemaphoreTake(mixer->task_done, portMAX_DELAY);
    mixer_free_all(mixer);
    return ESP_OK;
}

esp_err_t audio_mixer_set_output_volume(audio_mixer_handle_t mixer, int percent)
{
    if (mixer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (percent < 0 || percent > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mixer->codec_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(mixer->mtx, portMAX_DELAY);
    int cret = esp_codec_dev_set_out_vol(mixer->codec_dev, percent);
    if (cret == ESP_CODEC_DEV_OK) {
        mixer->cfg.output_volume = percent;
    }
    xSemaphoreGive(mixer->mtx);
    if (cret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "set_out_vol=%d failed: %d", percent, cret);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t audio_mixer_get_output_volume(audio_mixer_handle_t mixer, int *out_percent)
{
    if (mixer == NULL || out_percent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mixer->codec_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    int vol = 0;
    xSemaphoreTake(mixer->mtx, portMAX_DELAY);
    if (esp_codec_dev_get_out_vol(mixer->codec_dev, &vol) != ESP_CODEC_DEV_OK) {
        /* Some codecs have no getter; fall back to the shadow copy. */
        vol = mixer->cfg.output_volume;
    }
    xSemaphoreGive(mixer->mtx);
    *out_percent = vol;
    return ESP_OK;
}

esp_err_t audio_mixer_set_output_mute(audio_mixer_handle_t mixer, bool mute)
{
    if (mixer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mixer->codec_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(mixer->mtx, portMAX_DELAY);
    int cret = esp_codec_dev_set_out_mute(mixer->codec_dev, mute);
    if (cret == ESP_CODEC_DEV_OK) {
        mixer->output_muted = mute;
    }
    xSemaphoreGive(mixer->mtx);
    if (cret == ESP_CODEC_DEV_NOT_SUPPORT) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (cret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "set_out_mute=%d failed: %d", (int)mute, cret);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t audio_mixer_get_output_mute(audio_mixer_handle_t mixer, bool *out_muted)
{
    if (mixer == NULL || out_muted == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mixer->codec_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    bool muted = false;
    xSemaphoreTake(mixer->mtx, portMAX_DELAY);
    if (esp_codec_dev_get_out_mute(mixer->codec_dev, &muted) == ESP_CODEC_DEV_OK) {
        mixer->output_muted = muted;
    } else {
        /* Fall back to cached mute state when the codec lacks readback. */
        muted = mixer->output_muted;
    }
    xSemaphoreGive(mixer->mtx);
    *out_muted = muted;
    return ESP_OK;
}

esp_err_t audio_mixer_open_track(audio_mixer_handle_t mixer, audio_mixer_track_role_t role, const char *owner_tag, audio_mixer_track_handle_t *out_track)
{
    if (mixer == NULL || out_track == NULL ||
            owner_tag == NULL || owner_tag[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (role != AUDIO_MIXER_TRACK_SYSTEM && role != AUDIO_MIXER_TRACK_APP) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_track = NULL;
    xSemaphoreTake(mixer->mtx, portMAX_DELAY);
    struct audio_mixer_track *t = NULL;
    int begin = role == AUDIO_MIXER_TRACK_SYSTEM ? 0 : 1;
    int end = role == AUDIO_MIXER_TRACK_SYSTEM ? 1 : AUDIO_MIXER_TRACK_COUNT;
    for (int i = begin; i < end; ++i) {
        if (!mixer->tracks[i].open && !mixer->tracks[i].closing) {
            t = &mixer->tracks[i];
            break;
        }
    }
    if (!t) {
        xSemaphoreGive(mixer->mtx);
        return ESP_ERR_INVALID_STATE;
    }
    t->owner_tag = strdup(owner_tag);
    if (t->owner_tag == NULL) {
        xSemaphoreGive(mixer->mtx);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(t->io_mtx, portMAX_DELAY);
    (void)xStreamBufferReset(t->ring);
    t->streaming = false;
    t->consumed_frames = 0;
    t->missing_frames = 0;
    t->gain = t->current_gain = 1.0f;
    t->last_error = ESP_OK;
    t->generation++;
    t->open = true;
    xSemaphoreGive(t->io_mtx);
    xSemaphoreGive(mixer->mtx);

    *out_track = t;
    return ESP_OK;
}

esp_err_t audio_mixer_close_track(audio_mixer_track_handle_t track)
{
    if (track == NULL || track->parent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    struct audio_mixer_t *m = track->parent;
    xSemaphoreTake(m->mtx, portMAX_DELAY);
    if (!track->open) {
        xSemaphoreGive(m->mtx);
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(track->io_mtx, portMAX_DELAY);
    track->open = false;
    track->closing = true;
    track->space_cb = NULL;
    track->space_ctx = NULL;
    (void)xStreamBufferReset(track->ring);
    bool waiting = track->in_flight;
    xSemaphoreGive(track->io_mtx);
    xSemaphoreGive(m->mtx);
    /* Keep this slot unavailable until the codec has returned its current block. */
    while (waiting) {
        vTaskDelay(1);
        xSemaphoreTake(track->io_mtx, portMAX_DELAY);
        waiting = track->in_flight;
        xSemaphoreGive(track->io_mtx);
    }
    xSemaphoreTake(m->mtx, portMAX_DELAY);
    xSemaphoreTake(track->io_mtx, portMAX_DELAY);
    track->closing = false;
    if (track->owner_tag) {
        free(track->owner_tag);
        track->owner_tag = NULL;
    }
    xSemaphoreGive(track->io_mtx);
    xSemaphoreGive(m->mtx);
    return ESP_OK;
}

/* Caller holds io_mtx; all writes preserve the ring's complete-frame invariant. */
static size_t mixer_write_locked(audio_mixer_track_handle_t track, const void *pcm, size_t bytes)
{
    size_t sent = 0;
    if (track->open && track->last_error == ESP_OK) {
        size_t room = xStreamBufferSpacesAvailable(track->ring);
        size_t count = bytes < room ? bytes : room;
        count -= count % track->parent->bytes_per_frame;
        sent = xStreamBufferSend(track->ring, pcm, count, 0);
        if (sent) {
            track->streaming = true;
        }
    }
    return sent;
}

size_t audio_mixer_track_try_write(audio_mixer_track_handle_t track, const void *pcm, size_t bytes)
{
    if (!track || !pcm || !track->parent || bytes % track->parent->bytes_per_frame) {
        return 0;
    }
    xSemaphoreTake(track->io_mtx, portMAX_DELAY);
    size_t sent = mixer_write_locked(track, pcm, bytes);
    xSemaphoreGive(track->io_mtx);
    return sent;
}

size_t audio_mixer_track_write(audio_mixer_track_handle_t track, const void *pcm, size_t bytes)
{
    if (!track || !pcm || !bytes || !track->parent || bytes % track->parent->bytes_per_frame) {
        return 0;
    }
    xSemaphoreTake(track->io_mtx, portMAX_DELAY);
    uint32_t generation = track->generation;
    xSemaphoreGive(track->io_mtx);
    TickType_t started = xTaskGetTickCount();
    size_t total = 0;
    while (total < bytes) {
        xSemaphoreTake(track->io_mtx, portMAX_DELAY);
        bool open = track->open && track->generation == generation && track->last_error == ESP_OK;
        if (open) {
            total += mixer_write_locked(track, (const uint8_t *)pcm + total, bytes - total);
        }
        xSemaphoreGive(track->io_mtx);
        if (total == bytes || !open || pdTICKS_TO_MS(xTaskGetTickCount() - started) >= AUDIO_MIXER_WRITE_TIMEOUT_MS) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(AUDIO_MIXER_IO_RETRY_MS));
    }
    return total;
}

esp_err_t audio_mixer_track_set_gain(audio_mixer_track_handle_t track, float gain)
{
    if (!track || !track->parent || !isfinite(gain) || gain < 0 || gain > 2) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(track->io_mtx, portMAX_DELAY);
    esp_err_t err = track->open ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        track->gain = gain;
    }
    xSemaphoreGive(track->io_mtx);
    return err;
}

esp_err_t audio_mixer_track_register_space_cb(audio_mixer_track_handle_t track, audio_mixer_space_cb_t cb, void *ctx)
{
    if (!track || !track->parent) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(track->io_mtx, portMAX_DELAY);
    esp_err_t err = track->open ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        track->space_cb = cb;
        track->space_ctx = ctx;
        if (cb) {
            cb(ctx);
        }
    }
    xSemaphoreGive(track->io_mtx);
    return err;
}

esp_err_t audio_mixer_get_app_track_usage(audio_mixer_handle_t mixer, size_t *total, size_t *used)
{
    if (!mixer || !total || !used) {
        return ESP_ERR_INVALID_ARG;
    }
    *total = CONFIG_AUDIO_MIXER_APP_TRACK_NUM;
    *used = 0;
    xSemaphoreTake(mixer->mtx, portMAX_DELAY);
    for (size_t i = 1; i < AUDIO_MIXER_TRACK_COUNT; ++i) {
        *used += mixer->tracks[i].open || mixer->tracks[i].closing;
    }
    xSemaphoreGive(mixer->mtx);
    return ESP_OK;
}

esp_err_t audio_mixer_track_flush(audio_mixer_track_handle_t track)
{
    if (track == NULL || track->parent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(track->io_mtx, portMAX_DELAY);
    uint32_t generation = track->generation;
    xSemaphoreGive(track->io_mtx);
    TickType_t start = xTaskGetTickCount();
    do {
        xSemaphoreTake(track->io_mtx, portMAX_DELAY);
        esp_err_t err = track->open && track->generation == generation ? track->last_error : ESP_ERR_INVALID_STATE;
        bool drained = track->ring && !xStreamBufferBytesAvailable(track->ring) && !track->in_flight;
        xSemaphoreGive(track->io_mtx);
        if (err != ESP_OK) {
            return err;
        }
        if (drained) {
            return ESP_OK;
        }
        vTaskDelay(1);
    } while (pdTICKS_TO_MS(xTaskGetTickCount() - start) < AUDIO_MIXER_FLUSH_TIMEOUT_MS);
    return ESP_ERR_TIMEOUT;
}

esp_err_t audio_mixer_track_stop(audio_mixer_track_handle_t track)
{
    if (track == NULL || track->parent == NULL || track->io_mtx == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(track->io_mtx, portMAX_DELAY);
    if (track->open && track->ring) {
        track->generation++;
        track->last_error = ESP_OK;
        (void)xStreamBufferReset(track->ring);
        track->streaming = false;
        track->consumed_frames = 0;
        track->missing_frames = 0;
    }
    xSemaphoreGive(track->io_mtx);
    return ESP_OK;
}

esp_err_t audio_mixer_track_info(audio_mixer_track_handle_t track, uint32_t *sample_rate, uint8_t *channels, uint8_t *bits)
{
    if (track == NULL || track->parent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const audio_mixer_config_t *cfg = &track->parent->cfg;
    if (sample_rate) {
        *sample_rate = cfg->sample_rate;
    }
    if (channels) {
        *channels    = cfg->channels;
    }
    if (bits) {
        *bits        = cfg->bits;
    }
    return ESP_OK;
}

esp_err_t audio_mixer_track_get_status(audio_mixer_track_handle_t track, audio_mixer_track_status_t *status)
{
    if (!track || !track->parent || !status) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(track->io_mtx, portMAX_DELAY);
    if (!track->open || !track->ring) {
        xSemaphoreGive(track->io_mtx);
        return ESP_ERR_INVALID_STATE;
    }
    status->queued_bytes = xStreamBufferBytesAvailable(track->ring);
    status->capacity_bytes = status->queued_bytes + xStreamBufferSpacesAvailable(track->ring);
    status->consumed_frames = track->consumed_frames;
    status->missing_frames = track->missing_frames;
    status->in_flight_bytes = track->in_flight_bytes;
    status->last_error = track->last_error;
    xSemaphoreGive(track->io_mtx);
    return ESP_OK;
}

esp_err_t audio_mixer_get_config(audio_mixer_handle_t instance, audio_mixer_config_t *config)
{
    if (!instance || !config) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(instance->mtx, portMAX_DELAY);
    *config = instance->cfg;
    xSemaphoreGive(instance->mtx);
    return ESP_OK;
}
