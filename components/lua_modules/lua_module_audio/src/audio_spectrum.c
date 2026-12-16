/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include "esp_dsp.h"

typedef struct {
    audio_tap_t tap;
    uint32_t fft_size;
    uint32_t hop_size;
    uint32_t bands;
    float min_hz;
    float max_hz;
    uint32_t position;
    uint32_t filled;
    uint32_t since_result;
    float *work;
    float *raw;
    float *window;
    float *fft;
    float *bands_db;
    uint16_t *edges;
    float window_sum;
    float peak_frequency;
    float peak_db;
    bool has_result;
} audio_spectrum_t;

/* The dependency's global tables are initialized once and then remain read-only. */
static StaticSemaphore_t s_fft_mutex_storage;
static SemaphoreHandle_t s_fft_mutex;
static portMUX_TYPE s_fft_init_guard = portMUX_INITIALIZER_UNLOCKED;

static esp_err_t spectrum_fft_init(void)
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
    esp_err_t err = dsps_fft2r_initialized ? ESP_OK : dsps_fft2r_init_fc32(NULL, AUDIO_SPECTRUM_MAX_FFT);
    if (err == ESP_OK && dsps_fft_w_table_size < AUDIO_SPECTRUM_MAX_FFT) {
        err = ESP_ERR_NOT_SUPPORTED;
    }
    xSemaphoreGive(mutex);
    return err;
}

static void spectrum_destroy(audio_tap_t *tap)
{
    audio_spectrum_t *s = (audio_spectrum_t *)tap;
    free(s->work);
    s->work = NULL;
    free(s->edges);
    s->edges = NULL;
    free(s);
}

static void spectrum_reset_locked(audio_tap_t *tap)
{
    audio_spectrum_t *s = (audio_spectrum_t *)tap;
    s->position = s->filled = s->since_result = 0;
    s->peak_frequency = 0;
    s->peak_db = AUDIO_TAP_SILENCE_DB;
    s->has_result = false;
    if (s->raw) {
        memset(s->raw, 0, (size_t)s->fft_size * sizeof(float));
    }
    if (s->bands_db) {
        memset(s->bands_db, 0, (size_t)s->bands * sizeof(float));
    }
}

static esp_err_t spectrum_compute(audio_spectrum_t *s)
{
    uint32_t n = s->fft_size;
    /* Subtract window mean to suppress DC leakage without allocating a second ring buffer. */
    double sum = 0;
    for (uint32_t i = 0; i < n; ++i) {
        sum += s->raw[i];
    }
    double mean = sum / n;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t at = (s->position + i) % n;
        s->fft[2 * i] = (float)(s->raw[at] - mean) * s->window[i];
        s->fft[2 * i + 1] = 0;
    }
    esp_err_t err = dsps_fft2r_fc32(s->fft, n);
    if (err == ESP_OK) {
        err = dsps_bit_rev_fc32(s->fft, n);
    }
    if (err != ESP_OK) {
        return err;
    }
    float peak_amplitude = 0;
    s->peak_frequency = 0;
    for (uint32_t b = 0; b < s->bands; ++b) {
        double energy = 0;
        for (uint32_t bin = s->edges[b]; bin < s->edges[b + 1]; ++bin) {
            float re = s->fft[2 * bin], im = s->fft[2 * bin + 1];
            float amplitude = 2.0f * sqrtf(re * re + im * im) / s->window_sum;
            energy += (double)amplitude * amplitude;
            if (amplitude > peak_amplitude) {
                peak_amplitude = amplitude;
                s->peak_frequency = (float)bin * s->tap.format.sample_rate / n;
            }
        }
        s->bands_db[b] = audio_tap_db((float)sqrt(energy / (s->edges[b + 1] - s->edges[b])));
    }
    s->peak_db = audio_tap_db(peak_amplitude);
    s->has_result = true;
    return ESP_OK;
}

static esp_err_t spectrum_push_locked(audio_tap_t *tap, const void *pcm, size_t bytes, bool *updated)
{
    audio_spectrum_t *s = (audio_spectrum_t *)tap;
    *updated = false;
    const uint8_t *data = pcm;
    size_t sample_bytes = s->tap.format.bits / 8;
    size_t frames = bytes / s->tap.format.bytes_per_frame;
    for (size_t i = 0; i < frames; ++i) {
        double mono = 0;
        for (uint32_t ch = 0; ch < s->tap.format.channels; ++ch) {
            mono += audio_tap_sample(data + i * s->tap.format.bytes_per_frame + ch * sample_bytes, s->tap.format.bits);
        }
        mono /= s->tap.format.channels;
        s->raw[s->position] = (float)mono;
        s->position = (s->position + 1) % s->fft_size;
        if (s->filled < s->fft_size) {
            s->filled++;
        }
    }
    if (frames > UINT32_MAX - s->since_result) {
        s->since_result = s->hop_size + (uint32_t)(frames % s->hop_size);
    } else {
        s->since_result += (uint32_t)frames;
    }
    if (s->filled == s->fft_size && s->since_result >= s->hop_size) {
        esp_err_t err = spectrum_compute(s);
        if (err != ESP_OK) {
            return err;
        }
        s->since_result %= s->hop_size;
        *updated = true;
    }
    return ESP_OK;
}

static const audio_tap_ops_t s_spectrum_ops = {
    .push_locked = spectrum_push_locked,
    .reset_locked = spectrum_reset_locked,
    .destroy = spectrum_destroy,
};

static esp_err_t spectrum_create(const audio_format_t *format, uint32_t fft_size, uint32_t hop_size, uint32_t bands,
                                   float min_hz, float max_hz, audio_tap_t **out)
{
    if (!format || !fft_size || fft_size < 64 || fft_size > AUDIO_SPECTRUM_MAX_FFT || (fft_size & (fft_size - 1)) ||
            !hop_size || hop_size > fft_size || !bands || !isfinite(min_hz) || !isfinite(max_hz) ||
            min_hz < 0 || max_hz > format->sample_rate / 2.0f || min_hz >= max_hz) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t lo = (uint32_t)ceilf(min_hz * fft_size / format->sample_rate);
    uint32_t hi = (uint32_t)ceilf(max_hz * fft_size / format->sample_rate);
    if (lo < 1) {
        lo = 1;
    }
    if (hi > fft_size / 2) {
        hi = fft_size / 2;
    }
    if (lo >= hi || bands > hi - lo) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = spectrum_fft_init();
    if (err != ESP_OK) {
        return err;
    }
    *out = NULL;
    audio_spectrum_t *s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    s->fft_size = fft_size;
    s->hop_size = hop_size;
    s->bands = bands;
    s->min_hz = min_hz;
    s->max_hz = max_hz;
    s->peak_db = AUDIO_TAP_SILENCE_DB;
    err = audio_tap_init(&s->tap, &s_spectrum_ops, format);
    if (err != ESP_OK) {
        free(s);
        return err;
    }
    size_t floats = (size_t)4 * fft_size + bands;
    s->work = audio_work_alloc(floats * sizeof(float));
    s->edges = calloc(bands + 1, sizeof(*s->edges));
    if (!s->work || !s->edges) {
        audio_tap_release(&s->tap);
        return ESP_ERR_NO_MEM;
    }
    memset(s->work, 0, floats * sizeof(float));
    s->raw = s->work;
    s->window = s->raw + fft_size;
    s->fft = s->window + fft_size;
    s->bands_db = s->fft + 2 * fft_size;
    dsps_wind_hann_f32(s->window, fft_size);
    for (uint32_t i = 0; i < fft_size; ++i) {
        s->window_sum += s->window[i];
    }
    s->edges[0] = (uint16_t)lo;
    for (uint32_t b = 1; b < bands; ++b) {
        uint32_t edge = (uint32_t)lroundf(expf(logf((float)lo) + logf((float)hi / lo) * b / bands));
        uint32_t minimum = s->edges[b - 1] + 1;
        uint32_t maximum = hi - (bands - b);
        s->edges[b] = (uint16_t)(edge < minimum ? minimum : edge > maximum ? maximum : edge);
    }
    s->edges[bands] = (uint16_t)hi;
    *out = &s->tap;
    return ESP_OK;
}

static int spectrum_result(lua_State *L, audio_tap_t *tap)
{
    audio_spectrum_t *s = (audio_spectrum_t *)tap;
    uint32_t bands = s->bands;
    size_t db_bytes = (size_t)bands * sizeof(float);
    float *snap = lua_newuserdata(L, db_bytes);
    /* Snapshot under mutex after Lua allocation so GC never runs while holding tap->lock. */
    xSemaphoreTake(tap->lock, portMAX_DELAY);
    bool has_result = s->has_result;
    float peak_frequency = s->peak_frequency;
    float peak_db = s->peak_db;
    if (has_result) {
        memcpy(snap, s->bands_db, db_bytes);
    }
    xSemaphoreGive(tap->lock);
    if (!has_result) {
        lua_pop(L, 1);
        lua_pushboolean(L, false);
        return 1;
    }
    lua_newtable(L);
    lua_createtable(L, (int)bands, 0);
    for (uint32_t b = 0; b < bands; ++b) {
        lua_pushnumber(L, snap[b]);
        lua_rawseti(L, -2, (lua_Integer)b + 1);
    }
    lua_setfield(L, -2, "bands");
    audio_set_number(L, "peak_freq_hz", peak_frequency);
    audio_set_number(L, "peak_db", peak_db);
    lua_remove(L, -2);
    return 1;
}

int lua_audio_spectrum_new(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "sample_rate");
    luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    audio_format_t format = audio_parse_format(L, 1, false, false);
    uint32_t fft_size = audio_option_integer(L, 1, "fft_size", 512, 64, AUDIO_SPECTRUM_MAX_FFT);
    luaL_argcheck(L, (fft_size & (fft_size - 1)) == 0, 1, "invalid FFT size");
    uint32_t hop_size = audio_option_integer(L, 1, "hop_size", fft_size, 1, fft_size);
    float min_hz = audio_option_number(L, 1, "min_hz", (float)format.sample_rate / fft_size, 0, format.sample_rate / 2.0f);
    float max_hz = audio_option_number(L, 1, "max_hz", format.sample_rate / 2.0f, 0, format.sample_rate / 2.0f);
    uint32_t bands = audio_option_integer(L, 1, "bands", 16, 1, fft_size / 2 - 1);
    luaL_argcheck(L, min_hz < max_hz, 1, "invalid frequency range");
    uint32_t lo = fmaxf(1, ceilf(min_hz * fft_size / format.sample_rate));
    uint32_t hi = fminf(fft_size / 2, ceilf(max_hz * fft_size / format.sample_rate));
    luaL_argcheck(L, lo < hi && bands <= hi - lo, 1, "bands exceed distinct frequency bins");
    lua_audio_tap_t *u = lua_newuserdata(L, sizeof(*u));
    memset(u, 0, sizeof(*u));
    luaL_setmetatable(L, AUDIO_SPECTRUM_META);
    claw_lua_guard_attach(L, &u->guard, "audio.spectrum", audio_tap_lua_release);
    esp_err_t err = spectrum_create(&format, fft_size, hop_size, bands, min_hz, max_hz, &u->tap);
    if (err == ESP_ERR_INVALID_ARG) {
        return luaL_error(L, "invalid spectrum configuration");
    }
    return err == ESP_OK ? 1 : audio_error(L, err, "io_error");
}

static int spectrum_push(lua_State *L)
{
    return audio_tap_push_lua(L, AUDIO_SPECTRUM_META, spectrum_result);
}

static int spectrum_last(lua_State *L)
{
    return spectrum_result(L, audio_tap_check_self(L, AUDIO_SPECTRUM_META));
}

static int spectrum_info(lua_State *L)
{
    audio_spectrum_t *s = (audio_spectrum_t *)audio_tap_check_self(L, AUDIO_SPECTRUM_META);
    lua_audio_push_format(L, &s->tap.format);
    audio_set_number(L, "fft_size", s->fft_size);
    audio_set_number(L, "hop_size", s->hop_size);
    audio_set_number(L, "bands", s->bands);
    audio_set_number(L, "min_hz", s->min_hz);
    audio_set_number(L, "max_hz", s->max_hz);
    /* Expose exact FFT bin boundary frequencies so callers can label logarithmic bands. */
    lua_createtable(L, (int)(s->bands + 1), 0);
    double bin_hz = (double)s->tap.format.sample_rate / s->fft_size;
    for (uint32_t i = 0; i <= s->bands; ++i) {
        lua_pushnumber(L, (double)s->edges[i] * bin_hz);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "band_edges_hz");
    return 1;
}

static int spectrum_reset(lua_State *L)
{
    return audio_tap_reset_lua(L, AUDIO_SPECTRUM_META);
}

static int spectrum_close(lua_State *L)
{
    return audio_tap_close_lua(L, AUDIO_SPECTRUM_META);
}

void audio_register_spectrum(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"push", spectrum_push}, {"last", spectrum_last}, {"info", spectrum_info}, {"reset", spectrum_reset}, {"close", spectrum_close}, {NULL, NULL}
    };
    audio_create_meta(L, AUDIO_SPECTRUM_META, methods, spectrum_close, NULL);
}
