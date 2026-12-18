/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "audio_sample_player";

#define SAMPLE_PLAYER_SAMPLES 64
#define SAMPLE_PLAYER_VOICES 16
#define SAMPLE_PLAYER_BLOCK_MS 20
#define SAMPLE_PLAYER_TASK_PRIORITY 9
#define SAMPLE_PLAYER_TASK_STACK 4096

typedef struct audio_sample_player *audio_sample_player_handle_t;
typedef struct {
    float gain;
    uint32_t sample_rate;
    uint8_t max_voices;
    size_t sample_budget_bytes;
    uint32_t attack_ms;
    uint32_t release_ms;
    float limit_threshold;
} audio_sample_player_config_t;
typedef struct {
    uint32_t active_voices;
    uint32_t loaded_samples;
    size_t sample_bytes;
    size_t sample_budget_bytes;
    uint32_t render_max_us;
    uint32_t rendered_blocks;
    esp_err_t error;
} audio_sample_player_status_t;

typedef struct {
    int32_t id;
    int16_t *pcm;
    uint32_t frames;
} sample_player_sample_t;
typedef struct {
    const sample_player_sample_t *sample;
    uint64_t position;
    uint64_t phase;
    uint32_t step;
    uint64_t end_frame;
    uint32_t pending;
    uint64_t sequence;
    float gain;
    bool loop;
} sample_player_voice_t;

struct audio_sample_player {
    audio_sample_player_config_t config;
    sample_player_sample_t samples[SAMPLE_PLAYER_SAMPLES];
    sample_player_voice_t voices[SAMPLE_PLAYER_VOICES];
    uint32_t sample_count;
    size_t sample_bytes;
    uint32_t frames;
    uint32_t attack_frames;
    uint32_t release_frames;
    uint64_t sequence;
    size_t low_water_bytes;
    float *acc;
    int16_t *pcm;
    audio_output_handle_t output;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t done;
    bool started;
    bool stop;
    audio_sample_player_status_t status;
};

typedef struct {
    claw_lua_guard_t guard;
    audio_sample_player_handle_t handle;
} lua_sample_player_t;

static uint32_t sample_player_count_active_voices(const audio_sample_player_handle_t s)
{
    uint32_t active = 0;
    for (uint32_t i = 0; i < s->config.max_voices; i++) {
        if (s->voices[i].sample) {
            active++;
        }
    }
    return active;
}

static void sample_player_stop_sample_voices(audio_sample_player_handle_t s, const sample_player_sample_t *slot)
{
    for (uint32_t i = 0; i < s->config.max_voices; i++) {
        if (s->voices[i].sample == slot) {
            s->voices[i].sample = NULL;
        }
    }
    s->status.active_voices = sample_player_count_active_voices(s);
}

static void sample_player_add_voice(audio_sample_player_handle_t s, const sample_player_sample_t *sample, float gain, uint64_t frames, uint32_t step, uint32_t pending, uint64_t sequence, bool loop)
{
    sample_player_voice_t *slot = &s->voices[0];
    for (uint32_t i = 0; i < s->config.max_voices; i++) {
        sample_player_voice_t *v = &s->voices[i];
        if (!v->sample) {
            slot = v;
            break;
        }
        if (v->sequence < slot->sequence) {
            slot = v;
        }
    }
    *slot = (sample_player_voice_t) {
        .sample = sample, .end_frame = frames, .step = step, .pending = pending, .gain = gain, .sequence = sequence, .loop = loop
    };
    s->status.active_voices = sample_player_count_active_voices(s);
}

static uint32_t sample_player_render(audio_sample_player_handle_t s)
{
    memset(s->acc, 0, s->frames * sizeof(float));
    uint32_t active = 0;
    for (uint32_t i = 0; i < s->config.max_voices; i++) {
        sample_player_voice_t *v = &s->voices[i];
        if (!v->sample) {
            continue;
        }
        uint32_t first = v->pending < s->frames ? v->pending : s->frames;
        v->pending -= first;
        for (uint32_t f = first; f < s->frames && v->position < v->end_frame; f++, v->position++) {
            float envelope = 1.0f;
            if (v->position < s->attack_frames) {
                envelope = (float)(v->position + 1) / s->attack_frames;
            }
            uint64_t remaining = v->end_frame - v->position;
            if (remaining < s->release_frames) {
                envelope = fminf(envelope, (float)remaining / s->release_frames);
            }
            /* Q16 phase keeps pitch stable without accumulating float error. */
            uint32_t index = (uint32_t)(v->phase >> 16);
            uint32_t next = index + 1 < v->sample->frames ? index + 1 : (v->loop ? 0 : index);
            float fraction = (float)(v->phase & 65535) / 65536.0f;
            float value = v->sample->pcm[index] + (v->sample->pcm[next] - v->sample->pcm[index]) * fraction;
            s->acc[f] += value * (v->gain / 32768.0f) * envelope;
            v->phase += v->step;
            if (v->loop) {
                v->phase %= (uint64_t)v->sample->frames << 16;
            }
        }
        if (v->position == v->end_frame) {
            v->sample = NULL;
        } else {
            active++;
        }
    }
    float threshold = s->config.limit_threshold;
    for (uint32_t i = 0; i < s->frames; i++) {
        float value = s->acc[i];
        float magnitude = fabsf(value);
        if (threshold > 0 && magnitude > threshold) {
            float over = (magnitude - threshold) / (1.0f - threshold);
            value = copysignf(threshold + (1.0f - threshold) * over / (1.0f + over), value);
        }
        s->pcm[i] = (int16_t)lrintf(fmaxf(-1.0f, fminf(1.0f, value)) * 32767.0f);
    }
    return active;
}

static void sample_player_task(void *arg)
{
    audio_sample_player_handle_t s = arg;
    esp_err_t err = ESP_OK;
    for (;;) {
        xSemaphoreTake(s->lock, portMAX_DELAY);
        bool stop = s->stop;
        xSemaphoreGive(s->lock);
        if (stop) {
            break;
        }
        audio_mixer_track_status_t track_status;
        err = audio_output_status(s->output, &track_status);
        if (err == ESP_OK) {
            err = track_status.last_error;
        }
        if (err != ESP_OK) {
            break;
        }
        /* Keep interactive audio shallow; recheck shutdown after each yield. */
        if (track_status.queued_bytes > s->low_water_bytes) {
            vTaskDelay(1);
            continue;
        }
        int64_t started = esp_timer_get_time();
        xSemaphoreTake(s->lock, portMAX_DELAY);
        uint32_t active = sample_player_render(s);
        s->status.active_voices = active;
        s->status.rendered_blocks++;
        xSemaphoreGive(s->lock);
        size_t bytes = s->frames * sizeof(int16_t), offset = 0;
        uint32_t elapsed = (uint32_t)(esp_timer_get_time() - started);
        while (offset < bytes) {
            xSemaphoreTake(s->lock, portMAX_DELAY); stop = s->stop; xSemaphoreGive(s->lock);
            if (stop) {
                break;
            }
            size_t written = 0;
            int64_t converted = esp_timer_get_time();
            err = audio_output_try_write(s->output, (const uint8_t *)s->pcm + offset, bytes - offset, &written);
            elapsed += (uint32_t)(esp_timer_get_time() - converted);
            offset += written;
            if (err != ESP_OK) {
                break;
            }
            if (!written) {
                vTaskDelay(1);
            }
        }
        if (err != ESP_OK || stop) {
            break;
        }
        xSemaphoreTake(s->lock, portMAX_DELAY);
        if (elapsed > s->status.render_max_us) {
            s->status.render_max_us = elapsed;
        }
        xSemaphoreGive(s->lock);
    }
    xSemaphoreTake(s->lock, portMAX_DELAY);
    s->status.error = err;
    xSemaphoreGive(s->lock);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Sample player output failed: %s", esp_err_to_name(err));
    }
    xSemaphoreGive(s->done);
    vTaskDelete(NULL);
}

static void audio_sample_player_delete(audio_sample_player_handle_t s)
{
    if (!s) {
        return;
    }
    if (s->started) {
        xSemaphoreTake(s->lock, portMAX_DELAY);
        s->stop = true;
        xSemaphoreGive(s->lock);
        xSemaphoreTake(s->done, portMAX_DELAY);
    }
    for (uint32_t i = 0; i < SAMPLE_PLAYER_SAMPLES; i++) {
        free(s->samples[i].pcm); s->samples[i].pcm = NULL;
    }
    audio_output_delete(s->output); s->output = NULL;
    if (s->done) {
        vSemaphoreDelete(s->done); s->done = NULL;
    }
    if (s->lock) {
        vSemaphoreDelete(s->lock); s->lock = NULL;
    }
    free(s->acc); s->acc = NULL;
    free(s->pcm); s->pcm = NULL;
    free(s); s = NULL;
}

static esp_err_t audio_sample_player_create(const audio_sample_player_config_t *config, audio_sample_player_handle_t *out)
{
    if (!config || !out || config->sample_budget_bytes < 2) {
        return ESP_ERR_INVALID_ARG;
    }
    if (config->sample_rate < 8000 || config->sample_rate > 48000 || config->max_voices < 1 || config->max_voices > SAMPLE_PLAYER_VOICES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (config->attack_ms > 1000 || config->release_ms > 1000 || !isfinite(config->limit_threshold) || config->limit_threshold < 0 || config->limit_threshold >= 1 || !isfinite(config->gain) || config->gain < 0 || config->gain > 2) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    audio_sample_player_handle_t s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    s->config = *config;
    s->frames = config->sample_rate * SAMPLE_PLAYER_BLOCK_MS / 1000;
    s->attack_frames = config->sample_rate * config->attack_ms / 1000;
    s->release_frames = config->sample_rate * config->release_ms / 1000;
    s->acc = audio_work_alloc(s->frames * sizeof(float));
    s->pcm = audio_work_alloc(s->frames * sizeof(int16_t));
    s->lock = xSemaphoreCreateMutex();
    s->done = xSemaphoreCreateBinary();
    esp_err_t err = ESP_ERR_NO_MEM;
    if (!s->acc || !s->pcm || !s->lock || !s->done) {
        goto fail;
    }
    audio_format_t src = {.sample_rate = config->sample_rate, .channels = 1, .bits = 16, .bytes_per_frame = 2};
    err = audio_output_create(&src, config->gain, &s->output);
    if (err != ESP_OK) {
        goto fail;
    }
    const audio_format_t *dst = audio_output_native_format(s->output);
    s->low_water_bytes = (size_t)dst->sample_rate * SAMPLE_PLAYER_BLOCK_MS / 1000 * dst->bytes_per_frame;
    *out = s;
    return ESP_OK;
fail:
    audio_sample_player_delete(s);
    return err;
}

static esp_err_t audio_sample_player_load(audio_sample_player_handle_t s, int32_t id, const uint8_t *pcm, size_t bytes)
{
    if (!s || !pcm || bytes < 2 || bytes % 2 != 0 || bytes > UINT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    int16_t *copy = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) {
        copy = malloc(bytes);
    }
    if (!copy) {
        ESP_LOGE(TAG, "Sample allocation failed: bytes=%u", (unsigned)bytes);
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < bytes / 2; i++) {
        copy[i] = (int16_t)((uint16_t)pcm[i * 2] | ((uint16_t)pcm[i * 2 + 1] << 8));
    }

    int16_t *old_pcm = NULL;
    xSemaphoreTake(s->lock, portMAX_DELAY);
    if (s->started && s->status.error != ESP_OK) {
        esp_err_t err = s->status.error;
        xSemaphoreGive(s->lock);
        free(copy); copy = NULL;
        return err;
    }
    sample_player_sample_t *existing = NULL;
    sample_player_sample_t *free_slot = NULL;
    for (uint32_t i = 0; i < SAMPLE_PLAYER_SAMPLES; i++) {
        if (s->samples[i].pcm) {
            if (s->samples[i].id == id) {
                existing = &s->samples[i];
                break;
            }
        } else if (!free_slot) {
            free_slot = &s->samples[i];
        }
    }
    if (existing) {
        size_t old_bytes = (size_t)existing->frames * sizeof(int16_t);
        if (bytes > s->config.sample_budget_bytes - (s->sample_bytes - old_bytes)) {
            xSemaphoreGive(s->lock);
            free(copy); copy = NULL;
            return ESP_ERR_NO_MEM;
        }
        /* Stop voices referencing the replaced buffer before swapping it. */
        sample_player_stop_sample_voices(s, existing);
        old_pcm = existing->pcm;
        existing->pcm = copy;
        existing->frames = (uint32_t)(bytes / 2);
        s->sample_bytes = s->sample_bytes - old_bytes + bytes;
    } else {
        if (!free_slot || bytes > s->config.sample_budget_bytes - s->sample_bytes) {
            xSemaphoreGive(s->lock);
            free(copy); copy = NULL;
            return ESP_ERR_NO_MEM;
        }
        *free_slot = (sample_player_sample_t) {
            .id = id, .pcm = copy, .frames = (uint32_t)(bytes / 2)
        };
        s->sample_count++;
        s->sample_bytes += bytes;
    }
    xSemaphoreGive(s->lock);
    free(old_pcm); old_pcm = NULL;
    return ESP_OK;
}

static esp_err_t audio_sample_player_unload(audio_sample_player_handle_t s, int32_t id)
{
    if (!s) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s->lock, portMAX_DELAY);
    if (s->started && s->status.error != ESP_OK) {
        esp_err_t err = s->status.error;
        xSemaphoreGive(s->lock);
        return err;
    }
    sample_player_sample_t *slot = NULL;
    for (uint32_t i = 0; i < SAMPLE_PLAYER_SAMPLES; i++) {
        if (s->samples[i].pcm && s->samples[i].id == id) {
            slot = &s->samples[i];
            break;
        }
    }
    if (!slot) {
        xSemaphoreGive(s->lock);
        return ESP_ERR_NOT_FOUND;
    }
    sample_player_stop_sample_voices(s, slot);
    int16_t *old_pcm = slot->pcm;
    size_t old_bytes = (size_t)slot->frames * sizeof(int16_t);
    *slot = (sample_player_sample_t) {
        0
    };
    s->sample_count--;
    s->sample_bytes -= old_bytes;
    xSemaphoreGive(s->lock);
    free(old_pcm); old_pcm = NULL;
    return ESP_OK;
}

static esp_err_t audio_sample_player_start(audio_sample_player_handle_t s)
{
    if (!s) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s->lock, portMAX_DELAY);
    if (s->started || !s->sample_count) {
        xSemaphoreGive(s->lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (xTaskCreate(sample_player_task, "audio_sample_player", SAMPLE_PLAYER_TASK_STACK, s, SAMPLE_PLAYER_TASK_PRIORITY, NULL) != pdPASS) {
        xSemaphoreGive(s->lock);
        return ESP_ERR_NO_MEM;
    }
    s->started = true;
    xSemaphoreGive(s->lock);
    return ESP_OK;
}

static esp_err_t audio_sample_player_get_status(audio_sample_player_handle_t s, audio_sample_player_status_t *status)
{
    if (!s || !status) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s->lock, portMAX_DELAY);
    *status = s->status;
    status->loaded_samples = s->sample_count;
    status->sample_bytes = s->sample_bytes;
    status->sample_budget_bytes = s->config.sample_budget_bytes;
    xSemaphoreGive(s->lock);
    return ESP_OK;
}

static esp_err_t audio_sample_player_trigger(audio_sample_player_handle_t s, int32_t id, float gain, uint32_t delay_ms, uint32_t duration_ms, float rate, bool loop, uint64_t *voice_id)
{
    if (!s || !voice_id || !isfinite(gain) || gain < 0 || gain > 1 || delay_ms > 1000 || duration_ms > 60000 || !isfinite(rate) || rate < 0.25f || rate > 4.0f) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s->lock, portMAX_DELAY);
    if (!s->started) {
        xSemaphoreGive(s->lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (s->status.error != ESP_OK) {
        esp_err_t err = s->status.error;
        xSemaphoreGive(s->lock);
        return err;
    }
    const sample_player_sample_t *sample = NULL;
    for (uint32_t i = 0; i < SAMPLE_PLAYER_SAMPLES; i++) {
        if (s->samples[i].pcm && s->samples[i].id == id) {
            sample = &s->samples[i];
            break;
        }
    }
    if (!sample) {
        xSemaphoreGive(s->lock);
        return ESP_ERR_NOT_FOUND;
    }
    uint32_t step = (uint32_t)lrintf(rate * 65536.0f);
    uint64_t natural = (((uint64_t)sample->frames << 16) + step - 1) / step;
    uint64_t frames = duration_ms ? (uint64_t)duration_ms * s->config.sample_rate / 1000 : (loop ? UINT64_MAX : natural);
    if (!loop && frames > natural) {
        frames = natural;
    }
    if (s->sequence == UINT64_MAX) {
        xSemaphoreGive(s->lock);
        return ESP_ERR_INVALID_STATE;
    }
    uint64_t sequence = ++s->sequence;
    sample_player_add_voice(s, sample, gain, frames, step, delay_ms * s->config.sample_rate / 1000, sequence, loop);
    *voice_id = sequence;
    xSemaphoreGive(s->lock);
    return ESP_OK;
}

static esp_err_t audio_sample_player_stop_voice(audio_sample_player_handle_t s, uint64_t voice_id)
{
    if (!s || !voice_id) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s->lock, portMAX_DELAY);
    if (!s->started) {
        xSemaphoreGive(s->lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (s->status.error != ESP_OK) {
        esp_err_t err = s->status.error;
        xSemaphoreGive(s->lock);
        return err;
    }
    for (uint32_t i = 0; i < s->config.max_voices; i++) {
        if (s->voices[i].sequence == voice_id) {
            s->voices[i].sample = NULL;
        }
    }
    s->status.active_voices = sample_player_count_active_voices(s);
    xSemaphoreGive(s->lock);
    return ESP_OK;
}

static esp_err_t audio_sample_player_clear(audio_sample_player_handle_t s)
{
    if (!s) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s->lock, portMAX_DELAY);
    if (!s->started) {
        xSemaphoreGive(s->lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (s->status.error != ESP_OK) {
        esp_err_t err = s->status.error;
        xSemaphoreGive(s->lock);
        return err;
    }
    for (uint32_t i = 0; i < s->config.max_voices; i++) {
        s->voices[i].sample = NULL;
    }
    s->status.active_voices = 0;
    xSemaphoreGive(s->lock);
    return ESP_OK;
}

static lua_sample_player_t *check_sample_player(lua_State *L)
{
    lua_sample_player_t *s = luaL_checkudata(L, 1, AUDIO_SAMPLER_META);
    luaL_argcheck(L, s->handle != NULL, 1, "sampler is closed");
    return s;
}

static int sample_player_result(lua_State *L, esp_err_t err)
{
    return audio_ok(L, err, "io_error");
}

static void sample_player_release(claw_lua_guard_t *guard)
{
    lua_sample_player_t *s = (lua_sample_player_t *)guard;
    audio_sample_player_delete(s->handle); s->handle = NULL;
    claw_lua_guard_detach(guard);
}

int lua_audio_sample_player_close(lua_State *L)
{
    sample_player_release(&((lua_sample_player_t *)luaL_checkudata(L, 1, AUDIO_SAMPLER_META))->guard);
    return sample_player_result(L, ESP_OK);
}

int lua_audio_sample_player_load(lua_State *L)
{
    lua_sample_player_t *s = check_sample_player(L);
    int32_t id = (int32_t)luaL_checkinteger(L, 2);
    size_t bytes;
    const uint8_t *pcm = audio_bytes(L, 3, 4, sizeof(int16_t), &bytes);
    luaL_argcheck(L, bytes > 0, 3, "empty PCM sample");
    return sample_player_result(L, audio_sample_player_load(s->handle, id, pcm, bytes));
}

int lua_audio_sample_player_unload(lua_State *L)
{
    lua_sample_player_t *s = check_sample_player(L);
    int32_t id = (int32_t)luaL_checkinteger(L, 2);
    return sample_player_result(L, audio_sample_player_unload(s->handle, id));
}

int lua_audio_sample_player_start(lua_State *L)
{
    return sample_player_result(L, audio_sample_player_start(check_sample_player(L)->handle));
}

int lua_audio_sample_player_trigger(lua_State *L)
{
    lua_sample_player_t *s = check_sample_player(L);
    int32_t id = (int32_t)luaL_checkinteger(L, 2);
    float gain = audio_option_number(L, 3, "gain", 1, 0, 1);
    uint32_t delay = audio_option_integer(L, 3, "delay_ms", 0, 0, 1000);
    uint32_t duration = audio_option_integer(L, 3, "duration_ms", 0, 0, 60000);
    float rate = audio_option_number(L, 3, "rate", 1, 0.25f, 4);
    bool loop = audio_option_boolean(L, 3, "loop", false);
    uint64_t *voice = lua_newuserdata(L, sizeof(*voice));
    *voice = 0;
    luaL_getmetatable(L, AUDIO_VOICE_META);
    lua_setmetatable(L, -2);
    /* Keep the owner alive and reject handles from another player. */
    lua_pushvalue(L, 1);
    lua_setuservalue(L, -2);
    esp_err_t err = audio_sample_player_trigger(s->handle, id, gain, delay, duration, rate, loop, voice);
    return err == ESP_OK ? 1 : sample_player_result(L, err);
}

int lua_audio_sample_player_stop(lua_State *L)
{
    lua_sample_player_t *s = check_sample_player(L);
    uint64_t *voice = luaL_checkudata(L, 2, AUDIO_VOICE_META);
    lua_getuservalue(L, 2);
    bool owned = lua_rawequal(L, 1, -1);
    lua_pop(L, 1);
    luaL_argcheck(L, owned, 2, "voice belongs to another sample player");
    return sample_player_result(L, audio_sample_player_stop_voice(s->handle, *voice));
}

int lua_audio_sample_player_clear(lua_State *L)
{
    return sample_player_result(L, audio_sample_player_clear(check_sample_player(L)->handle));
}

int lua_audio_sample_player_info(lua_State *L)
{
    audio_sample_player_handle_t s = check_sample_player(L)->handle;
    audio_format_t fmt = {.sample_rate = s->config.sample_rate, .channels = 1, .bits = 16, .bytes_per_frame = 2};
    lua_audio_push_format(L, &fmt);
    audio_set_count(L, "max_voices", s->config.max_voices);
    audio_set_count(L, "sample_budget_bytes", s->config.sample_budget_bytes);
    return 1;
}

int lua_audio_sample_player_status(lua_State *L)
{
    lua_sample_player_t *s = check_sample_player(L);
    audio_sample_player_status_t status = {0};
    esp_err_t err = audio_sample_player_get_status(s->handle, &status);
    if (err != ESP_OK) {
        return sample_player_result(L, err);
    }
    lua_newtable(L);
    audio_set_count(L, "active_voices", status.active_voices);
    audio_set_count(L, "loaded_samples", status.loaded_samples);
    audio_set_count(L, "sample_bytes", status.sample_bytes);
    audio_set_count(L, "sample_budget_bytes", status.sample_budget_bytes);
    audio_set_count(L, "render_max_us", status.render_max_us);
    audio_set_count(L, "rendered_blocks", status.rendered_blocks);
    lua_pushstring(L, esp_err_to_name(status.error));
    lua_setfield(L, -2, "last_error");
    return 1;
}

static int sample_player_gain(lua_State *L)
{
    audio_sample_player_handle_t s = check_sample_player(L)->handle;
    lua_Number gain = luaL_checknumber(L, 2);
    luaL_argcheck(L, isfinite(gain) && gain >= 0 && gain <= 2, 2, "gain must be 0..2");
    return audio_ok(L, audio_output_set_gain(s->output, gain), "io_error");
}

int lua_audio_sampler_new(lua_State *L)
{
    audio_sample_player_config_t config = {
        .sample_rate = audio_option_integer(L, 1, "sample_rate", 16000, 8000, 48000),
        .sample_budget_bytes = audio_option_integer(L, 1, "sample_budget_bytes", 2 * 1024 * 1024, 2, INT32_MAX),
        .max_voices = audio_option_integer(L, 1, "max_voices", 6, 1, SAMPLE_PLAYER_VOICES),
        .attack_ms = audio_option_integer(L, 1, "attack_ms", 0, 0, 1000),
        .release_ms = audio_option_integer(L, 1, "release_ms", 0, 0, 1000),
        .limit_threshold = audio_option_number(L, 1, "limit_threshold", 0, 0, 1),
        .gain = audio_option_number(L, 1, "gain", 1, 0, 2),
    };
    luaL_argcheck(L, config.limit_threshold < 1, 1, "limit threshold must be below one");
    lua_sample_player_t *s = lua_newuserdata(L, sizeof(*s));
    memset(s, 0, sizeof(*s));
    luaL_setmetatable(L, AUDIO_SAMPLER_META);
    claw_lua_guard_attach(L, &s->guard, "audio.sampler", sample_player_release);
    esp_err_t err = audio_sample_player_create(&config, &s->handle);
    return err == ESP_OK ? 1 : audio_error(L, err, "io_error");
}

void audio_register_sampler(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"load", lua_audio_sample_player_load}, {"unload", lua_audio_sample_player_unload}, {"start", lua_audio_sample_player_start}, {"trigger", lua_audio_sample_player_trigger},
        {"stop", lua_audio_sample_player_stop}, {"clear", lua_audio_sample_player_clear}, {"set_gain", sample_player_gain},
        {"info", lua_audio_sample_player_info}, {"status", lua_audio_sample_player_status}, {"close", lua_audio_sample_player_close}, {NULL, NULL},
    };
    audio_create_meta(L, AUDIO_SAMPLER_META, methods, lua_audio_sample_player_close, NULL);
    luaL_newmetatable(L, AUDIO_VOICE_META); lua_pop(L, 1);
}
