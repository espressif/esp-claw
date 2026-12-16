/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include "esp_log.h"

#define AUDIO_RATE_COMPLEXITY 3
#define AUDIO_RATE_INTERMEDIATE 48000

static const char *TAG = "audio_converter";

void audio_converter_destroy(audio_converter_t *c)
{
    if (!c) {
        return;
    }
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
    free(c->work[0]); c->work[0] = NULL;
    free(c->work[1]); c->work[1] = NULL;
    free(c->output); c->output = NULL;
    memset(c, 0, sizeof(*c));
}

esp_err_t audio_converter_create(audio_converter_t *c, const audio_format_t *src, const audio_format_t *dst)
{
    if (!c || !src || !dst) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(c, 0, sizeof(*c));
    c->src = *src;
    c->dst = *dst;
    if (audio_format_complete(&c->src) != ESP_OK || audio_format_complete(&c->dst) != ESP_OK ||
            src->sample_rate < 8000 || src->sample_rate > AUDIO_MAX_RATE || dst->sample_rate < 8000 || dst->sample_rate > AUDIO_MAX_RATE ||
            src->channels > 2 || dst->channels > 2 || (src->bits != 16 && src->bits != 32) || (dst->bits != 16 && dst->bits != 32)) {
        return ESP_ERR_INVALID_ARG;
    }
    c->bypass = audio_format_equal(src, dst);
    if (c->bypass) {
        return ESP_OK;
    }
    esp_ae_err_t err = ESP_AE_ERR_OK;
    const char *stage = "rate";
    if (src->sample_rate != dst->sample_rate) {
        esp_ae_rate_cvt_cfg_t cfg = {
            .src_rate = src->sample_rate, .dest_rate = dst->sample_rate, .channel = src->channels,
            .bits_per_sample = src->bits, .complexity = AUDIO_RATE_COMPLEXITY, .perf_type = ESP_AE_RATE_CVT_PERF_TYPE_MEMORY,
        };
        err = esp_ae_rate_cvt_open(&cfg, &c->rate);
        bool cross_intermediate = (src->sample_rate < AUDIO_RATE_INTERMEDIATE && dst->sample_rate > AUDIO_RATE_INTERMEDIATE) ||
                                  (src->sample_rate > AUDIO_RATE_INTERMEDIATE && dst->sample_rate < AUDIO_RATE_INTERMEDIATE);
        if ((err == ESP_AE_ERR_MEM_LACK || err == ESP_AE_ERR_NOT_SUPPORT) && cross_intermediate) {
            // Retry through 48 kHz when the direct conversion cannot be created.
            if (c->rate) {
                esp_ae_rate_cvt_close(c->rate); c->rate = NULL;
            }
            cfg.dest_rate = AUDIO_RATE_INTERMEDIATE;
            err = esp_ae_rate_cvt_open(&cfg, &c->rate);
            if (err == ESP_AE_ERR_OK) {
                cfg.src_rate = AUDIO_RATE_INTERMEDIATE; cfg.dest_rate = dst->sample_rate;
                err = esp_ae_rate_cvt_open(&cfg, &c->rate_second);
            }
        }
        c->block_frames = (uint64_t)src->sample_rate * AUDIO_PCM_BLOCK_MS / 1000;
        if (!c->block_frames) {
            c->block_frames = 1;
        }
        uint32_t frames = 0;
        if (err == ESP_AE_ERR_OK) {
            err = esp_ae_rate_cvt_get_max_out_sample_num(c->rate, c->block_frames, &frames);
        }
        if (err == ESP_AE_ERR_OK && c->rate_second) {
            err = esp_ae_rate_cvt_get_max_out_sample_num(c->rate_second, frames, &frames);
        }
        uint64_t ratio = ((uint64_t)c->block_frames * dst->sample_rate + src->sample_rate - 1) / src->sample_rate;
        if (ratio > UINT32_MAX - 1 || frames > UINT32_MAX - 1) {
            err = ESP_AE_ERR_INVALID_PARAMETER;
        }
        /* Keep both the backend bound and the rational sample-grid bound. */
        c->unit_output_bytes = (frames > ratio ? frames : ratio) * c->dst.bytes_per_frame;
    }
    if (err == ESP_AE_ERR_OK && src->channels != dst->channels) {
        stage = "channels";
        esp_ae_ch_cvt_cfg_t cfg = {.sample_rate = dst->sample_rate, .src_ch = src->channels, .dest_ch = dst->channels, .bits_per_sample = src->bits};
        err = esp_ae_ch_cvt_open(&cfg, &c->channels);
    }
    if (err == ESP_AE_ERR_OK && src->bits != dst->bits) {
        stage = "bits";
        esp_ae_bit_cvt_cfg_t cfg = {.sample_rate = dst->sample_rate, .channel = dst->channels, .src_bits = src->bits, .dest_bits = dst->bits};
        err = esp_ae_bit_cvt_open(&cfg, &c->bits);
    }
    if (err != ESP_AE_ERR_OK) {
        ESP_LOGE(TAG, "create %s %u -> %u failed: %d", stage, (unsigned)src->sample_rate, (unsigned)dst->sample_rate, err);
        audio_converter_destroy(c);
        return err == ESP_AE_ERR_MEM_LACK ? ESP_ERR_NO_MEM : ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

esp_err_t audio_converter_max_output(audio_converter_t *c, size_t in_bytes, size_t *out_bytes)
{
    if (!c || !out_bytes || !c->src.bytes_per_frame || in_bytes % c->src.bytes_per_frame) {
        return ESP_ERR_INVALID_ARG;
    }
    uint64_t frames = in_bytes / c->src.bytes_per_frame;
    if (frames > UINT32_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (c->rate) {
        uint64_t blocks = (frames + c->pending_frames) / c->block_frames;
        if (blocks > SIZE_MAX / c->unit_output_bytes) {
            return ESP_ERR_INVALID_SIZE;
        }
        *out_bytes = blocks * c->unit_output_bytes;
    } else {
        if (frames > SIZE_MAX / c->dst.bytes_per_frame) {
            return ESP_ERR_INVALID_SIZE;
        }
        *out_bytes = frames * c->dst.bytes_per_frame;
    }
    return ESP_OK;
}

esp_err_t audio_converter_prepare(audio_converter_t *c, uint32_t in_bytes)
{
    if (!c || !in_bytes) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t output;
    esp_err_t err = audio_converter_max_output(c, in_bytes, &output);
    if (err != ESP_OK) {
        return err;
    }
    if (output > c->max_output_bytes) {
        c->max_output_bytes = output;
    }
    if (c->bypass) {
        return ESP_OK;
    }
    size_t frames = in_bytes / c->src.bytes_per_frame;
    if (c->rate) {
        frames = c->unit_output_bytes / c->dst.bytes_per_frame;
        if (frames < c->block_frames) {
            frames = c->block_frames;
        }
    }
    size_t channels = c->src.channels > c->dst.channels ? c->src.channels : c->dst.channels;
    size_t sample_bytes = (c->src.bits > c->dst.bits ? c->src.bits : c->dst.bits) / 8;
    if (frames > SIZE_MAX / channels / sample_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t work = frames * channels * sample_bytes;
    if (work > c->work_bytes) {
        uint8_t *first = audio_work_alloc(work), *second = audio_work_alloc(work);
        if (!first || !second) {
            free(first);
            first = NULL;
            free(second);
            second = NULL;
            return ESP_ERR_NO_MEM;
        }
        if (c->pending_frames) {
            memcpy(first, c->work[0], c->pending_frames * c->src.bytes_per_frame);
        }
        free(c->work[0]); c->work[0] = first;
        free(c->work[1]); c->work[1] = second;
        c->work_bytes = work;
    }
    if (c->rate) {
        if (output < c->unit_output_bytes) {
            output = c->unit_output_bytes;
        }
        if (output > c->output_capacity) {
            uint8_t *data = audio_work_alloc(output);
            if (!data) {
                return ESP_ERR_NO_MEM;
            }
            free(c->output); c->output = data;
            c->output_capacity = output;
        }
    }
    return ESP_OK;
}

/* Fixed source blocks make resampling independent of the caller's byte slicing. */
static esp_err_t converter_run(audio_converter_t *c, uint32_t input_frames, uint8_t **out, uint32_t *out_bytes)
{
    uint8_t *current = c->work[0], *next = c->work[1];
    uint32_t frames = input_frames;
    esp_ae_err_t err = ESP_AE_ERR_OK;
    size_t max_channels = c->src.channels > c->dst.channels ? c->src.channels : c->dst.channels;
    size_t max_sample_bytes = (c->src.bits > c->dst.bits ? c->src.bits : c->dst.bits) / 8;
    uint32_t max_frames = (uint32_t)(c->work_bytes / (max_channels * max_sample_bytes));
    if (c->rate) {
        frames = max_frames;
        err = esp_ae_rate_cvt_process(c->rate, current, input_frames, next, &frames);
        uint8_t *swap = current; current = next; next = swap;
    }
    if (err == ESP_AE_ERR_OK && c->rate_second) {
        uint32_t output_frames = max_frames;
        err = esp_ae_rate_cvt_process(c->rate_second, current, frames, next, &output_frames);
        frames = output_frames;
        uint8_t *swap = current; current = next; next = swap;
    }
    if (err == ESP_AE_ERR_OK && frames && c->channels) {
        err = esp_ae_ch_cvt_process(c->channels, frames, current, next);
        uint8_t *swap = current; current = next; next = swap;
    }
    if (err == ESP_AE_ERR_OK && frames && c->bits) {
        err = esp_ae_bit_cvt_process(c->bits, frames, current, next);
        current = next;
    }
    if (err != ESP_AE_ERR_OK || c->output_frames > UINT64_MAX - frames) {
        return ESP_FAIL;
    }
    c->output_frames += frames;
    *out = current; *out_bytes = frames * c->dst.bytes_per_frame;
    return ESP_OK;
}

esp_err_t audio_converter_process(audio_converter_t *c, const uint8_t *in, uint32_t in_bytes, uint8_t **out, uint32_t *out_bytes)
{
    if (!c || !in || !out || !out_bytes || !in_bytes || c->finished || !c->src.bytes_per_frame || in_bytes % c->src.bytes_per_frame) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t input_frames = in_bytes / c->src.bytes_per_frame;
    if (c->input_frames > UINT64_MAX - input_frames) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (c->bypass) {
        c->input_frames += input_frames; c->output_frames += input_frames;
        *out = (uint8_t *)in; *out_bytes = in_bytes;
        return ESP_OK;
    }
    esp_err_t err = audio_converter_prepare(c, in_bytes);
    if (err != ESP_OK) {
        return err;
    }
    c->input_frames += input_frames;
    if (!c->rate) {
        memcpy(c->work[0], in, in_bytes);
        return converter_run(c, input_frames, out, out_bytes);
    }
    *out = c->output; *out_bytes = 0;
    while (input_frames) {
        uint32_t copy = c->block_frames - c->pending_frames;
        if (copy > input_frames) {
            copy = input_frames;
        }
        memcpy(c->work[0] + c->pending_frames * c->src.bytes_per_frame, in, copy * c->src.bytes_per_frame);
        in += copy * c->src.bytes_per_frame; input_frames -= copy; c->pending_frames += copy;
        if (c->pending_frames == c->block_frames) {
            uint8_t *data;
            uint32_t bytes;
            err = converter_run(c, c->pending_frames, &data, &bytes);
            if (err != ESP_OK || bytes > c->output_capacity - *out_bytes) {
                return err != ESP_OK ? err : ESP_ERR_INVALID_SIZE;
            }
            memcpy(c->output + *out_bytes, data, bytes); *out_bytes += bytes; c->pending_frames = 0;
        }
    }
    return ESP_OK;
}

esp_err_t audio_converter_finish(audio_converter_t *c, uint8_t **out, uint32_t *out_bytes)
{
    if (!c || !out || !out_bytes || !c->src.sample_rate || !c->dst.sample_rate || c->input_frames > UINT64_MAX / c->dst.sample_rate) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL; *out_bytes = 0;
    if (c->finished) {
        return ESP_OK;
    }
    uint64_t scaled = c->input_frames * c->dst.sample_rate;
    uint64_t first = scaled / c->src.sample_rate, last = first + (scaled % c->src.sample_rate != 0);
    if (c->rate && (c->pending_frames || c->output_frames < last)) {
        if (c->output_frames > last) {
            return ESP_ERR_INVALID_STATE;
        }
        if (!c->work[0]) {
            esp_err_t err = audio_converter_prepare(c, c->block_frames * c->src.bytes_per_frame);
            if (err != ESP_OK) {
                return err;
            }
        }
        size_t accum_bytes = 0;
        for (int iter = 0; iter < 4 && (c->pending_frames || c->output_frames < last); ++iter) {
            uint64_t previous = c->output_frames;
            if (c->pending_frames) {
                memset(c->work[0] + c->pending_frames * c->src.bytes_per_frame, 0,
                       (c->block_frames - c->pending_frames) * c->src.bytes_per_frame);
                c->pending_frames = 0;
            } else {
                memset(c->work[0], 0, c->block_frames * c->src.bytes_per_frame);
            }
            uint8_t *step = NULL;
            uint32_t step_bytes = 0;
            esp_err_t err = converter_run(c, c->block_frames, &step, &step_bytes);
            if (err != ESP_OK) {
                return err;
            }
            uint64_t available = c->output_frames - previous;
            if (!available) {
                break;
            }
            uint64_t keep = last - previous;
            if (keep > available) {
                keep = available;
            }
            c->output_frames = previous + keep;
            size_t copy_bytes = (size_t)keep * c->dst.bytes_per_frame;
            if (copy_bytes > c->output_capacity - accum_bytes) {
                size_t needed = accum_bytes + copy_bytes;
                uint8_t *grown = audio_work_alloc(needed);
                if (!grown) {
                    return ESP_ERR_NO_MEM;
                }
                if (accum_bytes) {
                    memcpy(grown, c->output, accum_bytes);
                }
                free(c->output);
                c->output = grown;
                c->output_capacity = needed;
            }
            if (copy_bytes) {
                memcpy(c->output + accum_bytes, step, copy_bytes);
                accum_bytes += copy_bytes;
            }
        }
        *out = c->output;
        *out_bytes = (uint32_t)accum_bytes;
    }
    if (c->output_frames < first || c->output_frames > last) {
        ESP_LOGE(TAG, "frames %u -> %u: in=%" PRIu64 " out=%" PRIu64 " expected=%" PRIu64 "..%" PRIu64,
                 (unsigned)c->src.sample_rate, (unsigned)c->dst.sample_rate, c->input_frames, c->output_frames, first, last);
        return ESP_ERR_INVALID_STATE;
    }
    c->finished = true;
    return ESP_OK;
}

typedef struct {
    claw_lua_guard_t guard;
    audio_converter_t converter;
    audio_format_t src;
    audio_format_t dst;
    uint8_t *pending;
    size_t pending_bytes;
    size_t pending_offset;
    size_t block_bytes;
    uint64_t consumed;
    uint64_t produced;
    esp_err_t error;
    bool opened;
    bool ending;
    bool tail_done;
} lua_converter_t;

static lua_converter_t *check_converter(lua_State *L)
{
    lua_converter_t *c = luaL_checkudata(L, 1, AUDIO_CONVERTER_META);
    luaL_argcheck(L, c->opened, 1, "converter is closed");
    return c;
}

static void converter_release(claw_lua_guard_t *guard)
{
    lua_converter_t *c = (lua_converter_t *)guard;
    audio_converter_destroy(&c->converter);
    c->pending = NULL;
    c->pending_bytes = c->pending_offset = 0;
    c->opened = false;
    claw_lua_guard_detach(guard);
}

static int converter_close(lua_State *L)
{
    converter_release(&((lua_converter_t *)luaL_checkudata(L, 1, AUDIO_CONVERTER_META))->guard);
    return audio_ok(L, ESP_OK, "io_error");
}

int lua_audio_converter_new(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    audio_format_t src = audio_parse_format_field(L, 1, "input", true, true, false, NULL, false);
    audio_format_t dst = audio_parse_format_field(L, 1, "output", false, false, false, &src, false);

    lua_converter_t *c = lua_newuserdata(L, sizeof(*c));
    memset(c, 0, sizeof(*c));
    luaL_setmetatable(L, AUDIO_CONVERTER_META);
    claw_lua_guard_attach(L, &c->guard, "audio.converter", converter_release);
    c->src = src;
    c->dst = dst;
    c->block_bytes = (size_t)src.sample_rate * AUDIO_PCM_BLOCK_MS / 1000 * src.bytes_per_frame;
    if (!c->block_bytes) {
        c->block_bytes = src.bytes_per_frame;
    }
    esp_err_t err = audio_converter_create(&c->converter, &c->src, &c->dst);
    if (err == ESP_OK) {
        err = audio_converter_prepare(&c->converter, (uint32_t)c->block_bytes);
    }
    if (err != ESP_OK) {
        converter_release(&c->guard);
        return audio_error(L, err, "io_error");
    }
    c->opened = true;
    return 1;
}

static int converter_convert_into(lua_State *L)
{
    lua_converter_t *c = check_converter(L);
    size_t bytes = 0;
    const uint8_t *data = audio_bytes(L, 2, 4, c->src.bytes_per_frame, &bytes);
    luaL_argcheck(L, bytes <= AUDIO_MAX_IO_BYTES, 2, "PCM input block is too large");
    claw_lua_buffer_handle_t out_buf = claw_lua_buffer_check(L, 3);
    size_t capacity = claw_lua_buffer_capacity(out_buf);
    capacity -= capacity % c->dst.bytes_per_frame;
    luaL_argcheck(L, capacity >= c->dst.bytes_per_frame, 3, "output must fit a PCM frame");
    if (c->error != ESP_OK || (c->ending && bytes > 0)) {
        return audio_error(L, ESP_ERR_INVALID_STATE, "io_error");
    }
    uint8_t *out = claw_lua_buffer_data(out_buf);
    size_t consumed = 0, produced = 0;
    if (c->converter.bypass) {
        size_t count = bytes < capacity ? bytes : capacity;
        if (count) {
            memcpy(out, data, count);
        }
        consumed = produced = count;
        if (c->ending && bytes == 0) {
            c->tail_done = true;
        }
        claw_lua_runtime_check_interrupt(L);
    } else {
        while (produced < capacity) {
            claw_lua_runtime_check_interrupt(L);
            if (c->pending_offset < c->pending_bytes) {
                size_t count = c->pending_bytes - c->pending_offset;
                if (count > capacity - produced) {
                    count = capacity - produced;
                }
                memcpy(out + produced, c->pending + c->pending_offset, count);
                c->pending_offset += count;
                produced += count;
            } else if (consumed < bytes) {
                size_t count = bytes - consumed;
                if (count > c->block_bytes) {
                    count = c->block_bytes;
                }
                uint8_t *converted = NULL;
                uint32_t out_bytes = 0;
                c->error = audio_converter_process(&c->converter, data + consumed, (uint32_t)count, &converted, &out_bytes);
                if (c->error == ESP_OK) {
                    consumed += count;
                    c->pending = converted;
                    c->pending_bytes = out_bytes;
                    c->pending_offset = 0;
                }
            } else if (c->ending && !c->tail_done) {
                uint8_t *tail = NULL;
                uint32_t tail_bytes = 0;
                c->error = audio_converter_finish(&c->converter, &tail, &tail_bytes);
                if (c->error == ESP_OK) {
                    c->pending = tail;
                    c->pending_bytes = tail_bytes;
                    c->pending_offset = 0;
                    c->tail_done = true;
                }
            } else {
                break;
            }
            if (c->error != ESP_OK) {
                c->consumed += consumed;
                c->produced += produced;
                return audio_error(L, c->error, "io_error");
            }
        }
    }
    c->consumed += consumed;
    c->produced += produced;
    lua_pushinteger(L, (lua_Integer)consumed);
    lua_pushinteger(L, (lua_Integer)produced);
    return 2;
}

static int converter_finish(lua_State *L)
{
    lua_converter_t *c = check_converter(L);
    if (c->error != ESP_OK) {
        return audio_error(L, ESP_ERR_INVALID_STATE, "io_error");
    }
    c->ending = true;
    lua_pushboolean(L, true);
    return 1;
}

static int converter_reset(lua_State *L)
{
    lua_converter_t *c = check_converter(L);
    audio_converter_destroy(&c->converter);
    c->pending = NULL;
    c->pending_bytes = c->pending_offset = 0;
    c->consumed = c->produced = 0;
    c->ending = c->tail_done = false;
    c->error = audio_converter_create(&c->converter, &c->src, &c->dst);
    if (c->error == ESP_OK) {
        c->error = audio_converter_prepare(&c->converter, (uint32_t)c->block_bytes);
    }
    if (c->error != ESP_OK) {
        audio_converter_destroy(&c->converter);
        return audio_error(L, c->error, "io_error");
    }
    return audio_ok(L, ESP_OK, "io_error");
}

static int converter_info(lua_State *L)
{
    lua_converter_t *c = check_converter(L);
    lua_newtable(L);
    lua_audio_push_format(L, &c->src);
    lua_setfield(L, -2, "input");
    lua_audio_push_format(L, &c->dst);
    lua_setfield(L, -2, "output");
    return 1;
}

static int converter_status(lua_State *L)
{
    lua_converter_t *c = check_converter(L);
    bool eof = c->ending && (c->converter.bypass || (c->tail_done && c->pending_offset == c->pending_bytes));
    const char *state = c->error != ESP_OK ? "failed" : eof ? "finished" : c->ending ? "finishing" : "open";
    lua_newtable(L);
    lua_pushstring(L, state);
    lua_setfield(L, -2, "state");
    audio_set_bool(L, "eof", eof && c->error == ESP_OK);
    audio_set_count(L, "pending_bytes", c->pending_bytes - c->pending_offset);
    audio_set_count(L, "pending_input_bytes", c->converter.bypass ? 0 : (uint64_t)c->converter.pending_frames * c->src.bytes_per_frame);
    audio_set_count(L, "consumed_bytes", c->consumed);
    audio_set_count(L, "produced_bytes", c->produced);
    lua_pushstring(L, esp_err_to_name(c->error));
    lua_setfield(L, -2, "last_error");
    return 1;
}

void audio_register_converter(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"convert_into", converter_convert_into}, {"finish", converter_finish}, {"reset", converter_reset},
        {"info", converter_info}, {"status", converter_status}, {"close", converter_close}, {NULL, NULL},
    };
    audio_create_meta(L, AUDIO_CONVERTER_META, methods, converter_close, NULL);
}
