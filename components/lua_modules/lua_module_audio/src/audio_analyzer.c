/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include "esp_heap_caps.h"
#include "esp_dsp.h"

#define AUDIO_ANALYSIS_SILENCE_DB (-120.0f)
#define AUDIO_DC_FEEDBACK 0.995f

struct audio_analysis {
    audio_analysis_config_t config;
    uint32_t window_size;
    uint32_t position;
    uint32_t filled;
    uint32_t since_result;
    float *work;
    float *raw;
    float *filtered;
    float *window;
    float *fft;
    float *band_db;
    uint16_t *edges;
    uint8_t *levels;
    float window_sum;
    float previous_x;
    float previous_y;
    float rms;
    float peak;
    float peak_frequency;
    float peak_band_db;
    bool has_result;
};

typedef struct {
    claw_lua_guard_t guard;
    audio_analysis_handle_t analysis;
} lua_analysis_t;

/* The dependency's global tables are initialized once and then remain read-only. */
static StaticSemaphore_t s_fft_mutex_storage;
static SemaphoreHandle_t s_fft_mutex;
static portMUX_TYPE s_fft_init_guard = portMUX_INITIALIZER_UNLOCKED;

static esp_err_t analysis_fft_init(void)
{
    taskENTER_CRITICAL(&s_fft_init_guard);
    if (!s_fft_mutex) {
        s_fft_mutex = xSemaphoreCreateMutexStatic(&s_fft_mutex_storage);
    }
    SemaphoreHandle_t mutex = s_fft_mutex;
    taskEXIT_CRITICAL(&s_fft_init_guard);
    if (!mutex) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    esp_err_t err = dsps_fft2r_initialized ? ESP_OK : dsps_fft2r_init_fc32(NULL, AUDIO_ANALYZER_MAX_FFT);
    if (err == ESP_OK && dsps_fft_w_table_size < AUDIO_ANALYZER_MAX_FFT) {
        err = ESP_ERR_NOT_SUPPORTED;
    }
    xSemaphoreGive(mutex);
    return err;
}

static float analysis_db(float value)
{
    return value > 0.000001f ? 20 * log10f(value) : AUDIO_ANALYSIS_SILENCE_DB;
}

void audio_analysis_delete(audio_analysis_handle_t a)
{
    if (!a) {
        return;
    }
    free(a->work); a->work = NULL;
    free(a->edges); a->edges = NULL;
    free(a->levels); a->levels = NULL;
    free(a); a = NULL;
}

esp_err_t audio_analysis_create(const audio_analysis_config_t *cfg, audio_analysis_handle_t *out)
{
    if (!cfg || !out || !cfg->format.sample_rate || cfg->format.sample_rate > AUDIO_MAX_RATE || !cfg->hop_size || cfg->hop_size > cfg->format.sample_rate ||
            cfg->format.channels < 1 || cfg->format.channels > 2 || (cfg->format.bits != 16 && cfg->format.bits != 32) ||
            !isfinite(cfg->min_db) || !isfinite(cfg->max_db) || cfg->min_db >= cfg->max_db ||
            !isfinite(cfg->smoothing) || cfg->smoothing < 0 || cfg->smoothing >= 1) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    uint32_t n = cfg->fft_size;
    if (n && (n < 64 || n > AUDIO_ANALYZER_MAX_FFT || (n & (n - 1)) || cfg->hop_size > n || !cfg->bands)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (n && (!isfinite(cfg->min_hz) || !isfinite(cfg->max_hz) || cfg->min_hz < 0 || cfg->max_hz > cfg->format.sample_rate / 2.0f || cfg->min_hz >= cfg->max_hz)) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t lo = n ? (uint32_t)ceilf(cfg->min_hz * n / cfg->format.sample_rate) : 0;
    uint32_t hi = n ? (uint32_t)ceilf(cfg->max_hz * n / cfg->format.sample_rate) : 0;
    if (n) {
        if (lo < 1) {
            lo = 1;
        }
        if (hi > n / 2) {
            hi = n / 2;
        }
        if (lo >= hi || cfg->bands > hi - lo) {
            return ESP_ERR_INVALID_ARG;
        }
        esp_err_t err = analysis_fft_init();
        if (err != ESP_OK) {
            return err;
        }
    }
    audio_analysis_handle_t a = calloc(1, sizeof(*a));
    if (!a) {
        return ESP_ERR_NO_MEM;
    }
    a->config = *cfg;
    audio_format_complete(&a->config.format);
    a->window_size = n ? n : cfg->hop_size;
    size_t floats = a->window_size + (n ? 4 * n + cfg->bands : 0);
    a->work = audio_work_alloc(floats * sizeof(float));
    if (!a->work) {
        audio_analysis_delete(a);
        return ESP_ERR_NO_MEM;
    }
    memset(a->work, 0, floats * sizeof(float));
    a->raw = a->work;
    if (n) {
        a->filtered = a->raw + n;
        a->window = a->filtered + n;
        a->fft = a->window + n;
        a->band_db = a->fft + 2 * n;
        a->edges = calloc(cfg->bands + 1, sizeof(*a->edges));
        a->levels = calloc(cfg->bands, sizeof(*a->levels));
        if (!a->edges || !a->levels) {
            audio_analysis_delete(a);
            return ESP_ERR_NO_MEM;
        }
        dsps_wind_hann_f32(a->window, n);
        for (uint32_t i = 0; i < n; ++i) {
            a->window_sum += a->window[i];
        }
        a->edges[0] = lo;
        for (uint32_t b = 1; b < cfg->bands; ++b) {
            uint32_t edge = (uint32_t)lroundf(expf(logf(lo) + logf((float)hi / lo) * b / cfg->bands));
            uint32_t minimum = a->edges[b - 1] + 1, maximum = hi - (cfg->bands - b);
            a->edges[b] = edge < minimum ? minimum : edge > maximum ? maximum : edge;
        }
        a->edges[cfg->bands] = hi;
    }
    *out = a;
    return ESP_OK;
}

void audio_analysis_reset(audio_analysis_handle_t a)
{
    if (!a) {
        return;
    }
    a->position = a->filled = a->since_result = 0;
    a->previous_x = a->previous_y = 0;
    a->has_result = false;
    memset(a->raw, 0, a->window_size * sizeof(float));
    if (a->filtered) {
        memset(a->filtered, 0, a->window_size * sizeof(float));
    }
}

static double analysis_sample(const uint8_t *pcm, uint8_t bits)
{
    if (bits == 16) {
        int16_t sample;
        memcpy(&sample, pcm, sizeof(sample));
        return sample / 32768.0;
    }
    int32_t sample; memcpy(&sample, pcm, sizeof(sample)); return sample / 2147483648.0;
}

static esp_err_t analysis_compute(audio_analysis_handle_t a)
{
    uint32_t n = a->window_size;
    double sum = 0;
    float peak = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t at = (a->position + i) % n;
        float value = a->raw[at];
        sum += (double)value * value;
        peak = fmaxf(peak, fabsf(value));
        if (a->config.fft_size) {
            a->fft[2 * i] = a->filtered[at] * a->window[i];
            a->fft[2 * i + 1] = 0;
        }
    }
    a->rms = sqrt(sum / n);
    a->peak = peak;
    if (!a->config.fft_size) {
        a->has_result = true;
        return ESP_OK;
    }
    esp_err_t err = dsps_fft2r_fc32(a->fft, n);
    if (err == ESP_OK) {
        err = dsps_bit_rev_fc32(a->fft, n);
    }
    if (err != ESP_OK) {
        return err;
    }
    float peak_amplitude = 0;
    a->peak_band_db = AUDIO_ANALYSIS_SILENCE_DB;
    a->peak_frequency = 0;
    for (uint32_t b = 0; b < a->config.bands; ++b) {
        double energy = 0;
        for (uint32_t bin = a->edges[b]; bin < a->edges[b + 1]; ++bin) {
            float re = a->fft[2 * bin], im = a->fft[2 * bin + 1];
            float amplitude = 2 * sqrtf(re * re + im * im) / a->window_sum;
            energy += (double)amplitude * amplitude;
            if (amplitude > peak_amplitude) {
                peak_amplitude = amplitude;
                a->peak_frequency = (float)bin * a->config.format.sample_rate / n;
            }
        }
        float db = analysis_db(sqrt(energy / (a->edges[b + 1] - a->edges[b])));
        if (a->has_result) {
            db = a->config.smoothing * a->band_db[b] + (1 - a->config.smoothing) * db;
        }
        a->band_db[b] = db;
        a->peak_band_db = fmaxf(a->peak_band_db, db);
        float level = (db - a->config.min_db) * 255 / (a->config.max_db - a->config.min_db);
        a->levels[b] = level <= 0 ? 0 : level >= 255 ? 255 : (uint8_t)lroundf(level);
    }
    a->has_result = true;
    return ESP_OK;
}

esp_err_t audio_analysis_push(audio_analysis_handle_t a, const void *pcm, size_t bytes, bool *updated)
{
    if (!a || !updated || (!pcm && bytes) || bytes % a->config.format.bytes_per_frame) {
        return ESP_ERR_INVALID_ARG;
    }
    *updated = false;
    const uint8_t *data = pcm;
    size_t sample_bytes = a->config.format.bits / 8;
    size_t frames = bytes / a->config.format.bytes_per_frame;
    for (size_t i = 0; i < frames; ++i) {
        double mono = 0;
        for (uint32_t ch = 0; ch < a->config.format.channels; ++ch) {
            mono += analysis_sample(data + i * a->config.format.bytes_per_frame + ch * sample_bytes, a->config.format.bits);
        }
        mono /= a->config.format.channels;
        a->raw[a->position] = mono;
        if (a->config.fft_size) {
            float filtered = mono;
            if (a->config.remove_dc) {
                filtered = mono - a->previous_x + AUDIO_DC_FEEDBACK * a->previous_y;
            }
            a->previous_x = mono; a->previous_y = filtered;
            a->filtered[a->position] = filtered;
        }
        a->position = (a->position + 1) % a->window_size;
        if (a->filled < a->window_size) {
            a->filled++;
        }
    }
    if (frames > UINT32_MAX - a->since_result) {
        a->since_result = a->config.hop_size + (uint32_t)(frames % a->config.hop_size);
    } else {
        a->since_result += frames;
    }
    if (a->filled == a->window_size && a->since_result >= a->config.hop_size) {
        esp_err_t err = analysis_compute(a);
        if (err != ESP_OK) {
            return err;
        }
        a->since_result %= a->config.hop_size;
        *updated = true;
    }
    return ESP_OK;
}

int audio_analysis_result(lua_State *L, audio_analysis_handle_t a)
{
    if (!a || !a->has_result) {
        lua_pushboolean(L, false);
        return 1;
    }
    lua_newtable(L);
    audio_set_number(L, "rms", a->rms); audio_set_number(L, "rms_db", analysis_db(a->rms));
    audio_set_number(L, "peak", a->peak); audio_set_number(L, "peak_db", analysis_db(a->peak));
    if (a->config.fft_size) {
        lua_createtable(L, a->config.bands, 0);
        for (uint32_t b = 0; b < a->config.bands; ++b) {
            lua_pushinteger(L, a->levels[b]);
            lua_rawseti(L, -2, b + 1);
        }
        lua_setfield(L, -2, "bands");
        audio_set_number(L, "peak_freq_hz", a->peak_frequency); audio_set_number(L, "peak_band_db", a->peak_band_db);
        audio_set_number(L, "fft_size", a->config.fft_size); audio_set_number(L, "sample_rate", a->config.format.sample_rate);
    }
    return 1;
}

static lua_analysis_t *check_analysis(lua_State *L)
{
    lua_analysis_t *a = luaL_checkudata(L, 1, AUDIO_ANALYZER_META);
    luaL_argcheck(L, a->analysis != NULL, 1, "analyzer is closed");
    return a;
}

static void analysis_release(claw_lua_guard_t *guard)
{
    lua_analysis_t *a = (lua_analysis_t *)guard;
    audio_analysis_delete(a->analysis); a->analysis = NULL;
    claw_lua_guard_detach(guard);
}

int lua_audio_analyzer_close(lua_State *L)
{
    analysis_release(&((lua_analysis_t *)luaL_checkudata(L, 1, AUDIO_ANALYZER_META))->guard);
    return audio_ok(L, ESP_OK, "io_error");
}

audio_analysis_config_t audio_analysis_options(lua_State *L, int index, const audio_format_t *format)
{
    audio_analysis_config_t cfg = {.format = *format};
    cfg.fft_size = audio_option_integer(L, index, "fft_size", 512, 0, AUDIO_ANALYZER_MAX_FFT);
    luaL_argcheck(L, !cfg.fft_size || (cfg.fft_size >= 64 && !(cfg.fft_size & (cfg.fft_size - 1))), index, "invalid FFT size");
    cfg.hop_size = audio_option_integer(L, index, "hop_size", cfg.fft_size ? cfg.fft_size : cfg.format.sample_rate / 10, 1, cfg.fft_size ? cfg.fft_size : cfg.format.sample_rate);
    cfg.min_db = audio_option_number(L, index, "min_db", -80, -120, 120);
    cfg.max_db = audio_option_number(L, index, "max_db", 0, -120, 120);
    cfg.smoothing = audio_option_number(L, index, "smoothing", 0, 0, 1);
    cfg.remove_dc = audio_option_boolean(L, index, "remove_dc", true);
    luaL_argcheck(L, cfg.min_db < cfg.max_db && cfg.smoothing < 1, index, "invalid dB range or smoothing");
    if (cfg.fft_size) {
        cfg.min_hz = audio_option_number(L, index, "min_hz", (float)cfg.format.sample_rate / cfg.fft_size, 0, cfg.format.sample_rate / 2.0f);
        cfg.max_hz = audio_option_number(L, index, "max_hz", cfg.format.sample_rate / 2.0f, 0, cfg.format.sample_rate / 2.0f);
        cfg.bands = audio_option_integer(L, index, "bands", 16, 1, cfg.fft_size / 2 - 1);
        uint32_t lo = fmaxf(1, ceilf(cfg.min_hz * cfg.fft_size / cfg.format.sample_rate));
        uint32_t hi = fminf(cfg.fft_size / 2, ceilf(cfg.max_hz * cfg.fft_size / cfg.format.sample_rate));
        luaL_argcheck(L, lo < hi && cfg.bands <= hi - lo, index, "bands exceed distinct frequency bins");
    }
    return cfg;
}

int lua_audio_analyzer_new(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "sample_rate"); luaL_checkinteger(L, -1); lua_pop(L, 1);
    audio_format_t format = audio_parse_format(L, 1, false, false);
    audio_analysis_config_t cfg = audio_analysis_options(L, 1, &format);
    lua_analysis_t *a = lua_newuserdata(L, sizeof(*a));
    memset(a, 0, sizeof(*a));
    luaL_setmetatable(L, AUDIO_ANALYZER_META);
    claw_lua_guard_attach(L, &a->guard, "audio.analyzer", analysis_release);
    esp_err_t err = audio_analysis_create(&cfg, &a->analysis);
    if (err == ESP_ERR_INVALID_ARG) {
        return luaL_error(L, "invalid analyzer configuration");
    }
    return err == ESP_OK ? 1 : audio_error(L, err, "io_error");
}

static int analysis_push(lua_State *L)
{
    audio_analysis_handle_t a = check_analysis(L)->analysis;
    size_t bytes;
    const uint8_t *pcm = audio_bytes(L, 2, 3, a->config.format.bytes_per_frame, &bytes);
    luaL_argcheck(L, bytes <= AUDIO_MAX_IO_BYTES, 3, "analysis block is too large");
    bool updated;
    esp_err_t err = audio_analysis_push(a, pcm, bytes, &updated);
    claw_lua_runtime_check_interrupt(L);
    if (err != ESP_OK) {
        return audio_error(L, err, "io_error");
    }
    if (!updated) {
        lua_pushboolean(L, false);
        return 1;
    }
    return audio_analysis_result(L, a);
}

static int analysis_last(lua_State *L)
{
    return audio_analysis_result(L, check_analysis(L)->analysis);
}
static int analysis_reset(lua_State *L)
{
    audio_analysis_reset(check_analysis(L)->analysis);
    return audio_ok(L, ESP_OK, "io_error");
}

void audio_register_analyzer(lua_State *L)
{
    static const luaL_Reg methods[] = {{"push", analysis_push}, {"last", analysis_last}, {"reset", analysis_reset}, {"close", lua_audio_analyzer_close}, {NULL, NULL}};
    audio_create_meta(L, AUDIO_ANALYZER_META, methods, lua_audio_analyzer_close, NULL);
}
