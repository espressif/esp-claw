/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_ae_rate_cvt.h"
#include "esp_ae_ch_cvt.h"
#include "esp_ae_bit_cvt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lua_module_audio.h"
#include "audio_hub.h"
#include "audio_playback.h"
#include "claw_lua_module.h"
#include "claw_lua_ipc.h"
#include "claw_lua_wait.h"
#include "esp_timer.h"
#include <stdatomic.h>

#define AUDIO_PCM_BLOCK_MS 20
#define AUDIO_MAX_RATE 192000
#define AUDIO_DEFAULT_RATE 16000
#define AUDIO_MAX_IO_BYTES (64 * 1024)
#define AUDIO_MAX_INPUT_BUFFER_MS 1000
#define AUDIO_FLUSH_TIMEOUT_MS 5000

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define AUDIO_INPUT_META "audio.input"
#define AUDIO_OUTPUT_META "audio.output"
#define AUDIO_PLAYER_META "audio.player"
#define AUDIO_SAMPLER_META "audio.sampler"
#define AUDIO_VOICE_META "audio.voice"
#define AUDIO_READER_META "audio.reader"
#define AUDIO_WRITER_META "audio.writer"
#define AUDIO_DECODER_META "audio.decoder"
#define AUDIO_ENCODER_META "audio.encoder"
#define AUDIO_METER_META "audio.meter"
#define AUDIO_SPECTRUM_META "audio.spectrum"
#define AUDIO_CONVERTER_META "audio.converter"

typedef struct {
    uint32_t sample_rate;
    uint8_t channels;
    uint8_t bits;
    uint8_t bytes_per_frame;
} audio_format_t;

typedef struct {
    bool bypass;
    audio_format_t src;
    audio_format_t dst;
    esp_ae_rate_cvt_handle_t rate;
    esp_ae_rate_cvt_handle_t rate_second;
    esp_ae_ch_cvt_handle_t channels;
    esp_ae_bit_cvt_handle_t bits;
    uint8_t *work[2];
    uint8_t *output;
    size_t work_bytes;
    size_t output_capacity;
    size_t unit_output_bytes;
    size_t max_output_bytes;
    uint32_t block_frames;
    uint32_t pending_frames;
    uint64_t input_frames;
    uint64_t output_frames;
    bool finished;
} audio_converter_t;

/* Formats and converters are private to the audio component. */
bool audio_format_equal(const audio_format_t *a, const audio_format_t *b);
esp_err_t audio_format_complete(audio_format_t *format);
void lua_audio_push_format(lua_State *L, const audio_format_t *format);
char *audio_uri_from_path(const char *path);
void audio_converter_destroy(audio_converter_t *converter);
esp_err_t audio_converter_create(audio_converter_t *converter, const audio_format_t *src, const audio_format_t *dst);
esp_err_t audio_converter_prepare(audio_converter_t *converter, uint32_t in_bytes);
esp_err_t audio_converter_process(audio_converter_t *converter, const uint8_t *in, uint32_t in_bytes, uint8_t **out, uint32_t *out_bytes);
int lua_audio_decoder_new(lua_State *L);
void audio_register_decoder(lua_State *L);
int lua_audio_player_new(lua_State *L);
int lua_audio_sampler_new(lua_State *L);

/* Only the owner job mutates a waiter's binding; callbacks retain a snapshot. */
typedef struct {
    portMUX_TYPE lock;
    claw_lua_waker_handle_t waker;
    size_t bindings;
} audio_waiter_t;

#define AUDIO_WAITER_INIT() {.lock = portMUX_INITIALIZER_UNLOCKED}

extern const claw_lua_wait_ops_t audio_closed_wait;

void audio_waiter_bind(void *ctx, claw_lua_wait_node_t *node);
void audio_waiter_unbind(void *ctx, claw_lua_wait_node_t *node);
void audio_waiter_wake(void *ctx);
int audio_error(lua_State *L, esp_err_t err, const char *fallback);
int audio_ok(lua_State *L, esp_err_t err, const char *fallback);
void audio_set_number(lua_State *L, const char *key, lua_Number value);
void audio_set_count(lua_State *L, const char *key, uint64_t value);
void audio_set_bool(lua_State *L, const char *key, bool value);
lua_Integer audio_option_integer(lua_State *L, int table, const char *key, lua_Integer def, lua_Integer min, lua_Integer max);
float audio_option_number(lua_State *L, int table, const char *key, float def, float min, float max);
bool audio_option_boolean(lua_State *L, int table, const char *key, bool def);
audio_format_t audio_parse_format(lua_State *L, int table, bool input, bool hardware_default);
audio_format_t audio_parse_format_field(lua_State *L, int opts, const char *field, bool required, bool require_rate,
                                        bool require_channels, const audio_format_t *fallback, bool hardware_default);
const uint8_t *audio_bytes(lua_State *L, int at, int count_at, size_t frame, size_t *bytes);
uint32_t audio_timeout(lua_State *L, int index, uint32_t def);
int64_t audio_deadline(uint32_t timeout);
void audio_create_meta(lua_State *L, const char *name, const luaL_Reg *methods, lua_CFunction close,
                       const claw_lua_wait_adapter_t *wait);
void *audio_work_alloc(size_t bytes);
void audio_apply_gain(void *pcm, size_t bytes, uint8_t bits, float gain);

/* Native objects are private to this component and never invoke Lua callbacks. */
typedef struct audio_output *audio_output_handle_t;
typedef struct audio_input *audio_input_handle_t;

esp_err_t audio_output_create(const audio_format_t *format, float gain, audio_output_handle_t *out);
void audio_output_delete(audio_output_handle_t output);
esp_err_t audio_output_try_write(audio_output_handle_t output, const void *pcm, size_t bytes, size_t *written);
esp_err_t audio_output_stop(audio_output_handle_t output);
esp_err_t audio_output_set_gain(audio_output_handle_t output, float gain);
esp_err_t audio_output_status(audio_output_handle_t output, audio_mixer_track_status_t *status);
const audio_format_t *audio_output_format(audio_output_handle_t output);
const audio_format_t *audio_output_native_format(audio_output_handle_t output);
claw_lua_wait_source_t audio_output_source(audio_output_handle_t output, bool drain);
esp_err_t audio_output_finish(audio_output_handle_t output);
size_t audio_output_block_bytes(audio_output_handle_t output);

esp_err_t audio_input_create(const audio_format_t *format, uint32_t buffer_ms, audio_input_handle_t *out);
void audio_input_delete(audio_input_handle_t input);
size_t audio_input_read(audio_input_handle_t input, void *pcm, size_t bytes);
esp_err_t audio_input_flush(audio_input_handle_t input);
void audio_input_set_gain(audio_input_handle_t input, float gain);
const audio_format_t *audio_input_format(audio_input_handle_t input);
claw_lua_wait_source_t audio_input_source(audio_input_handle_t input);
esp_err_t audio_input_status(audio_input_handle_t input, size_t *available, uint64_t *dropped);

void audio_register_input(lua_State *L);
void audio_register_output(lua_State *L);
int lua_audio_input_new(lua_State *L);
int lua_audio_output_new(lua_State *L);
esp_err_t audio_converter_finish(audio_converter_t *converter, uint8_t **out, uint32_t *out_bytes);
esp_err_t audio_converter_max_output(audio_converter_t *converter, size_t in_bytes, size_t *out_bytes);
int lua_audio_converter_new(lua_State *L);
void audio_register_converter(lua_State *L);
void audio_register_pcm(lua_State *L);
int lua_audio_pcm_gain(lua_State *L);
int lua_audio_pcm_mix(lua_State *L);
int lua_audio_pcm_tone(lua_State *L);

#define AUDIO_SPECTRUM_MAX_FFT 1024
#define AUDIO_TAP_SILENCE_DB (-120.0f)

typedef struct audio_tap audio_tap_t;

typedef struct {
    esp_err_t (*push_locked)(audio_tap_t *tap, const void *pcm, size_t bytes, bool *updated);
    void (*reset_locked)(audio_tap_t *tap);
    void (*destroy)(audio_tap_t *tap);
} audio_tap_ops_t;

struct audio_tap {
    const audio_tap_ops_t *ops;
    audio_format_t format;
    SemaphoreHandle_t lock;
    _Atomic uint32_t refs;
    bool attached;
};

typedef struct {
    claw_lua_guard_t guard;
    audio_tap_t *tap;
} lua_audio_tap_t;

esp_err_t audio_tap_init(audio_tap_t *tap, const audio_tap_ops_t *ops, const audio_format_t *format);
audio_tap_t *audio_tap_retain(audio_tap_t *tap);
void audio_tap_release(audio_tap_t *tap);
const audio_format_t *audio_tap_format(const audio_tap_t *tap);
audio_tap_t *audio_tap_check_arg(lua_State *L, int index);
audio_tap_t *audio_tap_check_self(lua_State *L, const char *meta);
esp_err_t audio_tap_attach(audio_tap_t *tap);
void audio_tap_detach(audio_tap_t *tap);
esp_err_t audio_tap_push(audio_tap_t *tap, const void *pcm, size_t bytes, bool *updated);
void audio_tap_reset(audio_tap_t *tap);
void audio_tap_lua_release(claw_lua_guard_t *guard);
int audio_tap_push_lua(lua_State *L, const char *meta, int (*push_result)(lua_State *, audio_tap_t *));
int audio_tap_reset_lua(lua_State *L, const char *meta);
int audio_tap_close_lua(lua_State *L, const char *meta);
float audio_tap_db(float value);
double audio_tap_sample(const uint8_t *pcm, uint8_t bits);

int lua_audio_meter_new(lua_State *L);
void audio_register_meter(lua_State *L);
int lua_audio_spectrum_new(lua_State *L);
void audio_register_spectrum(lua_State *L);

esp_err_t audio_service_acquire(audio_service_handle_t service);
void audio_service_release(audio_service_handle_t service);

#define AUDIO_HTTP_MAX_HEADERS 16
#define AUDIO_HTTP_MIN_TIMEOUT_MS 100
#define AUDIO_HTTP_MAX_TIMEOUT_MS 120000

typedef struct {
    uint32_t timeout_ms;
    audio_playback_header_t *headers;
    size_t header_count;
} audio_http_opts_t;

void audio_parse_http_opts(lua_State *L, int table, audio_http_opts_t *out);
esp_err_t audio_copy_http_opts(audio_http_opts_t *dst, const audio_http_opts_t *src);
void audio_free_http_opts(audio_http_opts_t *opts);
void audio_push_playback_error_fields(lua_State *L, audio_playback_error_t error_kind, int http_status);

/* Source arguments are validated before any native resource is acquired. */
const char *audio_check_source(lua_State *L, int index);
typedef struct audio_reader *audio_reader_handle_t;
esp_err_t audio_reader_create(audio_service_handle_t owner, const char *uri, const audio_format_t *format, size_t capacity, int64_t start_ms, audio_reader_handle_t *out);
esp_err_t audio_reader_create_with_opts(audio_service_handle_t owner, const char *uri, const audio_format_t *format, size_t capacity, int64_t start_ms, const audio_http_opts_t *http_opts, audio_reader_handle_t *out);
void audio_reader_delete(audio_reader_handle_t reader);
esp_err_t audio_reader_read(audio_reader_handle_t reader, void *pcm, size_t bytes, size_t *read, bool *eof);
const audio_format_t *audio_reader_format(audio_reader_handle_t reader);
claw_lua_wait_source_t audio_reader_source(audio_reader_handle_t reader);
void audio_register_reader(lua_State *L);
int lua_audio_reader_new(lua_State *L);

/* The sink serializes native notification replacement against mixer callbacks. */
esp_err_t audio_output_set_notify(audio_output_handle_t output, void (*notify)(void *), void *ctx);
void audio_register_player(lua_State *L);

/* Job waits never hold a sink or source mutex while sleeping. */
esp_err_t audio_output_drain(lua_State *L, audio_output_handle_t output, uint32_t timeout);
size_t audio_input_read_wait(lua_State *L, audio_input_handle_t input, void *pcm, size_t bytes, uint32_t timeout);
esp_err_t audio_reader_read_wait(lua_State *L, audio_reader_handle_t reader, void *pcm, size_t bytes, uint32_t timeout, size_t *read, bool *eof);

esp_err_t audio_input_error(audio_input_handle_t input);

void audio_register_sampler(lua_State *L);

bool audio_format_supported(const audio_format_t *format);

/* The prebuilt codec documents up to 40 KiB of C stack; never call it without headroom. */
#define AUDIO_CODEC_STACK_HEADROOM_BYTES (40 * 1024)
size_t audio_stack_available(void);

const char *audio_check_file_path(lua_State *L, int index, bool write);
