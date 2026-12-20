/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include <assert.h>
#include "esp_heap_caps.h"
#include "esp_cpu.h"
#include "freertos/idf_additions.h"

static bool closed_ready(void *ctx)
{
    (void)ctx;
    return true;
}

const claw_lua_wait_ops_t audio_closed_wait = {.ready = closed_ready};

void audio_waiter_bind(void *ctx, claw_lua_wait_node_t *node)
{
    audio_waiter_t *w = ctx;
    taskENTER_CRITICAL(&w->lock);
    assert(!w->bindings || w->waker == node->waker);
    if (!w->bindings++) {
        claw_lua_waker_retain(node->waker);
        w->waker = node->waker;
    }
    taskEXIT_CRITICAL(&w->lock);
}

void audio_waiter_unbind(void *ctx, claw_lua_wait_node_t *node)
{
    audio_waiter_t *w = ctx;
    taskENTER_CRITICAL(&w->lock);
    claw_lua_waker_handle_t handle = NULL;
    assert(w->bindings && w->waker == node->waker);
    if (!--w->bindings) {
        handle = w->waker;
        w->waker = NULL;
    }
    taskEXIT_CRITICAL(&w->lock);
    claw_lua_waker_release(handle);
}

void audio_waiter_wake(void *ctx)
{
    audio_waiter_t *w = ctx;
    taskENTER_CRITICAL(&w->lock);
    claw_lua_waker_handle_t handle = w->waker;
    claw_lua_waker_retain(handle);
    taskEXIT_CRITICAL(&w->lock);
    claw_lua_waker_wake(handle);
    claw_lua_waker_release(handle);
}

int audio_error(lua_State *L, esp_err_t err, const char *fallback)
{
    const char *code = fallback;
    switch (err) {
    case CLAW_LUA_ERR_BUSY: return claw_lua_module_error(L, "busy", "audio resource pool is full");
    case ESP_ERR_NO_MEM: code = "no_memory"; break;
    case ESP_ERR_TIMEOUT: code = "timeout"; break;
    case ESP_ERR_NOT_FOUND:
    case ESP_ERR_NOT_SUPPORTED: code = "not_available"; break;
    case ESP_ERR_INVALID_STATE: code = "invalid_state"; break;
    default: break;
    }
    return claw_lua_module_error(L, code, esp_err_to_name(err));
}

int audio_ok(lua_State *L, esp_err_t err, const char *fallback)
{
    if (err != ESP_OK) {
        return audio_error(L, err, fallback);
    }
    lua_pushboolean(L, true);
    return 1;
}

void audio_set_number(lua_State *L, const char *key, lua_Number value)
{
    lua_pushnumber(L, value);
    lua_setfield(L, -2, key);
}

void audio_set_count(lua_State *L, const char *key, uint64_t value)
{
    if (value <= (uint64_t)LUA_MAXINTEGER) {
        lua_pushinteger(L, (lua_Integer)value);
    } else {
        lua_pushnumber(L, (lua_Number)value);
    }
    lua_setfield(L, -2, key);
}

void audio_set_bool(lua_State *L, const char *key, bool value)
{
    lua_pushboolean(L, value);
    lua_setfield(L, -2, key);
}

lua_Integer audio_option_integer(lua_State *L, int table, const char *key, lua_Integer def, lua_Integer min, lua_Integer max)
{
    if (lua_isnoneornil(L, table)) {
        return def;
    }
    luaL_checktype(L, table, LUA_TTABLE);
    lua_getfield(L, table, key);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return def;
    }
    lua_Integer value = luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    if (value < min || value > max) {
        luaL_error(L, "audio: invalid %s", key);
    }
    return value;
}

float audio_option_number(lua_State *L, int table, const char *key, float def, float min, float max)
{
    if (lua_isnoneornil(L, table)) {
        return def;
    }
    luaL_checktype(L, table, LUA_TTABLE);
    lua_getfield(L, table, key);
    lua_Number value = lua_isnil(L, -1) ? def : luaL_checknumber(L, -1);
    lua_pop(L, 1);
    if (!isfinite(value) || value < min || value > max) {
        luaL_error(L, "audio: invalid %s", key);
    }
    return (float)value;
}

bool audio_option_boolean(lua_State *L, int table, const char *key, bool def)
{
    if (lua_isnoneornil(L, table)) {
        return def;
    }
    luaL_checktype(L, table, LUA_TTABLE);
    lua_getfield(L, table, key);
    bool value = def;
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TBOOLEAN);
        value = lua_toboolean(L, -1);
    }
    lua_pop(L, 1);
    return value;
}

static audio_format_t audio_default_format(bool input, bool hardware_default)
{
    audio_format_t fmt = {.sample_rate = AUDIO_DEFAULT_RATE, .channels = 1, .bits = 16};
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    if (hardware_default) {
        if (input) {
            audio_capture_handle_t capture = NULL;
            audio_capture_config_t config;
            if (audio_hub_get_capture(&capture) == ESP_OK && audio_capture_get_config(capture, &config) == ESP_OK) {
                fmt.sample_rate = config.sample_rate;
                fmt.channels = config.channels;
            }
        } else {
            audio_mixer_handle_t mixer = NULL;
            audio_mixer_config_t config;
            if (audio_hub_get_mixer(&mixer) == ESP_OK && audio_mixer_get_config(mixer, &config) == ESP_OK) {
                fmt.sample_rate = config.sample_rate;
                fmt.channels = config.channels;
            }
        }
    }
#else
    (void)input;
    (void)hardware_default;
#endif
    fmt.bytes_per_frame = fmt.channels * (fmt.bits / 8);
    return fmt;
}

static audio_format_t parse_format_table(lua_State *L, int table, const audio_format_t *base)
{
    audio_format_t fmt = *base;
    fmt.sample_rate = audio_option_integer(L, table, "sample_rate", fmt.sample_rate, 8000, AUDIO_MAX_RATE);
    fmt.channels = audio_option_integer(L, table, "channels", fmt.channels, 1, 2);
    fmt.bits = audio_option_integer(L, table, "bits", fmt.bits, 16, 32);
    if (fmt.bits != 16 && fmt.bits != 32) {
        luaL_error(L, "audio: bits must be 16 or 32");
    }
    fmt.bytes_per_frame = fmt.channels * (fmt.bits / 8);
    return fmt;
}

audio_format_t audio_parse_format(lua_State *L, int table, bool input, bool hardware_default)
{
    audio_format_t base = audio_default_format(input, hardware_default);
    return parse_format_table(L, table, &base);
}

audio_format_t audio_parse_format_field(lua_State *L, int opts, const char *field, bool required, bool require_rate,
                                        bool require_channels, const audio_format_t *fallback, bool hardware_default)
{
    luaL_checktype(L, opts, LUA_TTABLE);
    audio_format_t base = fallback ? *fallback : audio_default_format(false, hardware_default);
    lua_getfield(L, opts, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        luaL_argcheck(L, !required, opts, "missing required format table");
        return base;
    }
    luaL_checktype(L, -1, LUA_TTABLE);
    int tbl = lua_gettop(L);
    if (require_rate) {
        lua_getfield(L, tbl, "sample_rate");
        luaL_checkinteger(L, -1);
        lua_pop(L, 1);
    }
    if (require_channels) {
        lua_getfield(L, tbl, "channels");
        luaL_checkinteger(L, -1);
        lua_pop(L, 1);
    }
    audio_format_t fmt = parse_format_table(L, tbl, &base);
    lua_pop(L, 1);
    return fmt;
}

const uint8_t *audio_bytes(lua_State *L, int at, int count_at, size_t frame, size_t *bytes)
{
    size_t capacity = 0;
    const uint8_t *data;
    if (lua_type(L, at) == LUA_TSTRING) {
        data = (const uint8_t *)lua_tolstring(L, at, &capacity);
    } else {
        claw_lua_buffer_handle_t buffer = claw_lua_buffer_check(L, at);
        capacity = claw_lua_buffer_capacity(buffer);
        data = claw_lua_buffer_data(buffer);
    }
    size_t default_bytes = lua_type(L, at) == LUA_TSTRING ? capacity : capacity - capacity % frame;
    lua_Integer n = luaL_optinteger(L, count_at, default_bytes);
    luaL_argcheck(L, n >= 0 && (size_t)n <= capacity && (size_t)n % frame == 0, count_at, "outside buffer or partial PCM frame");
    *bytes = (size_t)n;
    return data;
}

uint32_t audio_timeout(lua_State *L, int index, uint32_t def)
{
    if (lua_isnoneornil(L, index)) {
        return def;
    }
    lua_Integer ms = luaL_checkinteger(L, index);
    luaL_argcheck(L, ms >= 0 && (uint64_t)ms <= UINT32_MAX, index, "invalid timeout");
    return ms;
}

int64_t audio_deadline(uint32_t timeout)
{
    return timeout == CLAW_LUA_WAIT_INFINITE ? 0 : esp_timer_get_time() + (int64_t)timeout * 1000;
}

void audio_create_meta(lua_State *L, const char *name, const luaL_Reg *methods, lua_CFunction close, const claw_lua_wait_adapter_t *wait)
{
    if (luaL_newmetatable(L, name)) {
        lua_pushcfunction(L, close); lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, close); lua_setfield(L, -2, "__close");
        lua_newtable(L); luaL_setfuncs(L, methods, 0); lua_setfield(L, -2, "__index");
        if (wait) {
            claw_lua_wait_register_metatable(L, -1, wait);
        }
    }
    lua_pop(L, 1);
}

void audio_apply_gain(void *pcm, size_t bytes, uint8_t bits, float gain)
{
    if (!bytes || gain == 1) {
        return;
    }
    if (gain == 0) {
        memset(pcm, 0, bytes);
        return;
    }
    uint8_t *data = pcm;
    size_t sample_bytes = bits / 8;
    for (size_t i = 0; i < bytes; i += sample_bytes) {
        int32_t sample;
        if (bits == 16) {
            int16_t value;
            memcpy(&value, data + i, sizeof(value));
            sample = value;
        } else {
            memcpy(&sample, data + i, sizeof(sample));
        }
        double value = (double)sample * gain;
        if (bits == 16) {
            int16_t out = value >= INT16_MAX ? INT16_MAX : value <= INT16_MIN ? INT16_MIN : (int16_t)value;
            memcpy(data + i, &out, sizeof(out));
        } else {
            int32_t out = value >= INT32_MAX ? INT32_MAX : value <= INT32_MIN ? INT32_MIN : (int32_t)value;
            memcpy(data + i, &out, sizeof(out));
        }
    }
}

void *audio_work_alloc(size_t bytes)
{
    void *ptr = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return ptr ? ptr : heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

bool audio_format_equal(const audio_format_t *a, const audio_format_t *b)
{
    return a && b && a->sample_rate == b->sample_rate && a->channels == b->channels && a->bits == b->bits;
}

esp_err_t audio_format_complete(audio_format_t *fmt)
{
    if (!fmt || fmt->sample_rate == 0 || fmt->channels == 0 || fmt->bits == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (fmt->bits != 8 && fmt->bits != 16 && fmt->bits != 24 && fmt->bits != 32) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t frame = (size_t)fmt->channels * (fmt->bits / 8);
    if (frame > UINT8_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    fmt->bytes_per_frame = frame;
    return ESP_OK;
}

void lua_audio_push_format(lua_State *L, const audio_format_t *fmt)
{
    lua_newtable(L);
    lua_pushinteger(L, fmt->sample_rate);
    lua_setfield(L, -2, "sample_rate");
    lua_pushinteger(L, fmt->channels);
    lua_setfield(L, -2, "channels");
    lua_pushinteger(L, fmt->bits);
    lua_setfield(L, -2, "bits");
    lua_pushinteger(L, fmt->bytes_per_frame);
    lua_setfield(L, -2, "bytes_per_frame");
}

bool audio_format_supported(const audio_format_t *format)
{
    return format && format->sample_rate >= 8000 && format->sample_rate <= AUDIO_MAX_RATE &&
           format->channels >= 1 && format->channels <= 2 && (format->bits == 16 || format->bits == 32) &&
           format->bytes_per_frame == format->channels * (format->bits / 8);
}

size_t audio_stack_available(void)
{
#if portSTACK_GROWTH < 0
    uintptr_t base = (uintptr_t)xTaskGetStackStart(NULL), current = (uintptr_t)esp_cpu_get_sp();
    return current > base ? current - base : 0;
#else
    return 0;
#endif
}

static bool has_ctl_linebreaks(const char *str, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (str[i] == '\r' || str[i] == '\n' || str[i] == '\0') {
            return true;
        }
    }
    return false;
}

void audio_free_http_opts(audio_http_opts_t *opts)
{
    if (!opts) {
        return;
    }
    if (opts->headers) {
        for (size_t i = 0; i < opts->header_count; i++) {
            free((void *)opts->headers[i].name);
            free((void *)opts->headers[i].value);
        }
        free(opts->headers);
        opts->headers = NULL;
    }
    opts->header_count = 0;
    opts->timeout_ms = 0;
}

esp_err_t audio_copy_http_opts(audio_http_opts_t *dst, const audio_http_opts_t *src)
{
    if (!dst) {
        return ESP_ERR_INVALID_ARG;
    }
    audio_free_http_opts(dst);
    if (!src) {
        return ESP_OK;
    }
    dst->timeout_ms = src->timeout_ms;
    if (src->header_count == 0) {
        return ESP_OK;
    }
    dst->headers = calloc(src->header_count, sizeof(*dst->headers));
    if (!dst->headers) {
        return ESP_ERR_NO_MEM;
    }
    dst->header_count = src->header_count;
    for (size_t i = 0; i < src->header_count; i++) {
        char *name = src->headers[i].name ? strdup(src->headers[i].name) : NULL;
        char *value = src->headers[i].value ? strdup(src->headers[i].value) : NULL;
        if (!name || !value) {
            free(name);
            free(value);
            audio_free_http_opts(dst);
            return ESP_ERR_NO_MEM;
        }
        dst->headers[i].name = name;
        dst->headers[i].value = value;
    }
    return ESP_OK;
}

void audio_parse_http_opts(lua_State *L, int table, audio_http_opts_t *out)
{
    memset(out, 0, sizeof(*out));
    if (lua_isnoneornil(L, table)) {
        return;
    }
    luaL_checktype(L, table, LUA_TTABLE);
    out->timeout_ms = (uint32_t)audio_option_integer(L, table, "timeout_ms", 0, 0, AUDIO_HTTP_MAX_TIMEOUT_MS);
    if (out->timeout_ms > 0 && out->timeout_ms < AUDIO_HTTP_MIN_TIMEOUT_MS) {
        luaL_argerror(L, table, "timeout_ms must be 0 or 100..120000");
    }

    lua_getfield(L, table, "headers");
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return;
    }
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        luaL_argerror(L, table, "headers must be a table");
    }
    int hdr_tbl = lua_gettop(L);
    size_t count = 0;
    lua_pushnil(L);
    while (lua_next(L, hdr_tbl) != 0) {
        if (lua_type(L, -2) != LUA_TSTRING || lua_type(L, -1) != LUA_TSTRING) {
            lua_pop(L, 3);
            audio_free_http_opts(out);
            luaL_argerror(L, table, "headers keys and values must be strings");
        }
        size_t klen = 0, vlen = 0;
        const char *k = lua_tolstring(L, -2, &klen);
        const char *v = lua_tolstring(L, -1, &vlen);
        if (klen == 0 || has_ctl_linebreaks(k, klen) || has_ctl_linebreaks(v, vlen)) {
            lua_pop(L, 3);
            audio_free_http_opts(out);
            luaL_argerror(L, table, "invalid HTTP header name or value");
        }
        if (count >= AUDIO_HTTP_MAX_HEADERS) {
            lua_pop(L, 3);
            audio_free_http_opts(out);
            luaL_argerror(L, table, "too many custom HTTP headers");
        }
        audio_playback_header_t *grown = realloc(out->headers, (count + 1) * sizeof(*grown));
        if (!grown) {
            lua_pop(L, 3);
            audio_free_http_opts(out);
            luaL_error(L, "audio: out of memory");
        }
        out->headers = grown;
        char *name = strdup(k);
        char *val = strdup(v);
        if (!name || !val) {
            free(name);
            free(val);
            lua_pop(L, 3);
            audio_free_http_opts(out);
            luaL_error(L, "audio: out of memory");
        }
        out->headers[count].name = name;
        out->headers[count].value = val;
        out->header_count = ++count;
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}

void audio_push_playback_error_fields(lua_State *L, audio_playback_error_t error_kind, int http_status)
{
    const char *code = audio_playback_error_name(error_kind);
    if (code) {
        lua_pushstring(L, code);
        lua_setfield(L, -2, "error_code");
    }
    if (http_status > 0) {
        lua_pushinteger(L, http_status);
        lua_setfield(L, -2, "http_status");
    }
}
