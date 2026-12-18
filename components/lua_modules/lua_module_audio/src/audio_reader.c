/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include "audio_playback.h"

#define AUDIO_READER_DEFAULT_BUFFER 8192
#define AUDIO_READER_MAX_BUFFER (64 * 1024)
#define AUDIO_READER_DEFAULT_MAX_BYTES (2 * 1024 * 1024)
#define AUDIO_READER_SPACE_WAIT_MS 20

struct audio_reader {
    audio_waiter_t waiter;
    audio_service_handle_t owner;
    audio_playback_handle_t playback;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t space;
    audio_format_t format;
    uint8_t *ring;
    size_t capacity;
    size_t head;
    size_t used;
    char *uri;
    audio_playback_state_t state;
    esp_err_t error;
    _Atomic bool closing;
    _Atomic bool seeking;
    bool admitted;
    bool eof;
};

typedef struct {
    claw_lua_guard_t guard;
    audio_reader_handle_t reader;
} lua_reader_t;

static esp_err_t reader_write(const void *pcm, size_t bytes, void *ctx)
{
    audio_reader_handle_t d = ctx;
    if ((!pcm && bytes) || bytes % d->format.bytes_per_frame) {
        return ESP_ERR_INVALID_SIZE;
    }
    const uint8_t *data = pcm;
    size_t offset = 0;
    while (offset < bytes) {
        if (d->closing) {
            return ESP_ERR_INVALID_STATE;
        }
        if (d->seeking) {
            return ESP_OK;
        }
        xSemaphoreTake(d->lock, portMAX_DELAY);
        size_t count = d->capacity - d->used;
        if (count > bytes - offset) {
            count = bytes - offset;
        }
        size_t tail = (d->head + d->used) % d->capacity;
        size_t first = count < d->capacity - tail ? count : d->capacity - tail;
        memcpy(d->ring + tail, data + offset, first);
        memcpy(d->ring, data + offset + first, count - first);
        d->used += count;
        xSemaphoreGive(d->lock);
        offset += count;
        if (count) {
            audio_waiter_wake(&d->waiter);
        }
        if (offset < bytes) {
            xSemaphoreTake(d->space, pdMS_TO_TICKS(AUDIO_READER_SPACE_WAIT_MS));
        }
    }
    return ESP_OK;
}

static void reader_event(const audio_playback_status_t *status, void *ctx)
{
    audio_reader_handle_t d = ctx;
    xSemaphoreTake(d->lock, portMAX_DELAY);
    if (!d->closing && !d->seeking) {
        d->state = status->state;
        /* The single-stream renderer completes every synchronous write before FINISHED. */
        if (status->state == AUDIO_PLAYER_FINISHED) {
            d->eof = true;
        }
        if (status->state == AUDIO_PLAYER_ERROR) {
            d->error = status->last_error ? status->last_error : ESP_FAIL;
        }
        if (status->state == AUDIO_PLAYER_STOPPED && !d->eof && d->error == ESP_OK) {
            d->error = ESP_ERR_INVALID_STATE;
        }
    }
    xSemaphoreGive(d->lock);
    audio_waiter_wake(&d->waiter);
}

static bool reader_ready(void *ctx)
{
    audio_reader_handle_t d = ctx;
    xSemaphoreTake(d->lock, portMAX_DELAY);
    bool ready = d->used || d->eof || d->error || d->closing;
    xSemaphoreGive(d->lock);
    return ready;
}

static const claw_lua_wait_ops_t s_reader_wait = {.ready = reader_ready, .bind = audio_waiter_bind, .unbind = audio_waiter_unbind};

claw_lua_wait_source_t audio_reader_source(audio_reader_handle_t d)
{
    return (claw_lua_wait_source_t) {
        .ops = &s_reader_wait, .ctx = d
    };
}

void audio_reader_delete(audio_reader_handle_t d)
{
    if (!d) {
        return;
    }
    d->closing = true;
    if (d->space) {
        xSemaphoreGive(d->space);
    }
    audio_waiter_wake(&d->waiter);
    /* Never hold the ring lock while joining a producer blocked on a full ring. */
    audio_playback_delete(d->playback); d->playback = NULL;
    if (d->admitted) {
        audio_service_release(d->owner);
        d->admitted = false;
    }
    if (d->space) {
        vSemaphoreDelete(d->space);
        d->space = NULL;
    }
    if (d->lock) {
        vSemaphoreDelete(d->lock);
        d->lock = NULL;
    }
    free(d->ring); d->ring = NULL;
    free(d->uri); d->uri = NULL;
    free(d); d = NULL;
}

esp_err_t audio_reader_create(audio_service_handle_t owner, const char *uri, const audio_format_t *format, size_t capacity, int64_t start_ms, audio_reader_handle_t *out)
{
    if (!owner || !uri || !*uri || !audio_format_supported(format) || !out || capacity < format->bytes_per_frame || capacity > AUDIO_READER_MAX_BUFFER || start_ms < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    audio_reader_handle_t d = calloc(1, sizeof(*d));
    if (!d) {
        return ESP_ERR_NO_MEM;
    }
    d->waiter = (audio_waiter_t)AUDIO_WAITER_INIT();
    d->owner = owner; d->format = *format;
    d->capacity = capacity - capacity % format->bytes_per_frame;
    d->state = AUDIO_PLAYER_PREPARING;
    d->lock = xSemaphoreCreateMutex(); d->space = xSemaphoreCreateBinary();
    d->ring = audio_work_alloc(d->capacity);
    d->uri = audio_uri_from_path(uri);
    esp_err_t err = d->lock && d->space && d->ring && d->uri ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = audio_service_acquire(owner);
        d->admitted = err == ESP_OK;
    }
    const audio_playback_config_t config = {
        .output_format = {.sample_rate = format->sample_rate, .channels = format->channels, .bits = format->bits},
        .write = reader_write, .write_ctx = d, .event = reader_event, .event_ctx = d,
    };
    if (err == ESP_OK) {
        err = audio_playback_create(&config, &d->playback);
    }
    if (err == ESP_OK) {
        err = audio_playback_play_at(d->playback, d->uri, start_ms, false);
    }
    if (err != ESP_OK) {
        audio_reader_delete(d);
        return err;
    }
    *out = d;
    return ESP_OK;
}

esp_err_t audio_reader_read(audio_reader_handle_t d, void *pcm, size_t bytes, size_t *read, bool *eof)
{
    if (!d || !pcm || !read || !eof || !bytes || bytes % d->format.bytes_per_frame) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(d->lock, portMAX_DELAY);
    size_t count = bytes < d->used ? bytes : d->used;
    size_t first = count < d->capacity - d->head ? count : d->capacity - d->head;
    memcpy(pcm, d->ring + d->head, first);
    memcpy((uint8_t *)pcm + first, d->ring, count - first);
    d->head = (d->head + count) % d->capacity;
    d->used -= count;
    *read = count;
    *eof = d->eof && !d->used;
    esp_err_t err = count ? ESP_OK : d->error;
    xSemaphoreGive(d->lock);
    if (count) {
        xSemaphoreGive(d->space);
    }
    return err;
}

const audio_format_t *audio_reader_format(audio_reader_handle_t d)
{
    return d ? &d->format : NULL;
}

static lua_reader_t *check_reader(lua_State *L)
{
    lua_reader_t *d = luaL_checkudata(L, 1, AUDIO_READER_META);
    luaL_argcheck(L, d->reader != NULL, 1, "reader is closed");
    return d;
}

static void reader_release(claw_lua_guard_t *guard)
{
    lua_reader_t *d = (lua_reader_t *)guard;
    audio_reader_delete(d->reader); d->reader = NULL;
    claw_lua_guard_detach(guard);
}

static int reader_close(lua_State *L)
{
    reader_release(&((lua_reader_t *)luaL_checkudata(L, 1, AUDIO_READER_META))->guard);
    return audio_ok(L, ESP_OK, "decode_error");
}

int lua_audio_reader_new(lua_State *L)
{
    const char *uri = audio_check_source(L, 1);
    audio_format_t format = audio_parse_format(L, 2, false, true);
    size_t capacity = audio_option_integer(L, 2, "buffer_bytes", AUDIO_READER_DEFAULT_BUFFER, format.bytes_per_frame, AUDIO_READER_MAX_BUFFER);
    int64_t start_ms = (int64_t)audio_option_integer(L, 2, "start_ms", 0, 0, INT32_MAX);
    lua_reader_t *d = lua_newuserdata(L, sizeof(*d));
    memset(d, 0, sizeof(*d));
    luaL_setmetatable(L, AUDIO_READER_META);
    claw_lua_guard_attach(L, &d->guard, "audio.reader", reader_release);
    esp_err_t err = audio_reader_create(claw_lua_module_context(L, "audio"), uri, &format, capacity, start_ms, &d->reader);
    return err == ESP_OK ? 1 : audio_error(L, err, "decode_error");
}

esp_err_t audio_reader_read_wait(lua_State *L, audio_reader_handle_t d, void *pcm, size_t bytes, uint32_t timeout, size_t *read, bool *eof)
{
    int64_t deadline = audio_deadline(timeout);
    claw_lua_wait_source_t source = audio_reader_source(d);
    esp_err_t err;
    do {
        err = audio_reader_read(d, pcm, bytes, read, eof);
        if (err != ESP_OK || *read || *eof || !timeout) {
            break;
        }
        if (claw_lua_wait_any_until_try(L, &source, 1, deadline, NULL) != CLAW_LUA_WAIT_READY) {
            break;
        }
    } while (true);
    return err;
}

static int reader_read_into(lua_State *L)
{
    audio_reader_handle_t d = check_reader(L)->reader;
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_check(L, 2);
    size_t bytes;
    audio_bytes(L, 2, 3, d->format.bytes_per_frame, &bytes);
    luaL_argcheck(L, bytes > 0, 3, "empty PCM request");
    size_t read; bool eof;
    esp_err_t err = audio_reader_read_wait(L, d, claw_lua_buffer_data(buffer), bytes, audio_timeout(L, 4, CLAW_LUA_WAIT_INFINITE), &read, &eof);
    claw_lua_runtime_check_interrupt(L);
    if (err != ESP_OK) {
        return audio_error(L, err, "decode_error");
    }
    lua_pushinteger(L, read); lua_pushboolean(L, eof);
    return 2;
}

static int reader_read_string(lua_State *L)
{
    audio_reader_handle_t d = check_reader(L)->reader;
    lua_Integer bytes = luaL_checkinteger(L, 2);
    luaL_argcheck(L, bytes > 0 && bytes <= AUDIO_MAX_IO_BYTES && bytes % d->format.bytes_per_frame == 0, 2, "invalid PCM byte count");
    uint32_t timeout = audio_timeout(L, 3, CLAW_LUA_WAIT_INFINITE);
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    esp_err_t err = claw_lua_buffer_resize(buffer, bytes);
    if (err != ESP_OK) {
        return audio_error(L, err, "no_memory");
    }
    size_t read; bool eof;
    err = audio_reader_read_wait(L, d, claw_lua_buffer_data(buffer), bytes, timeout, &read, &eof);
    if (claw_lua_runtime_stop_requested(L)) {
        claw_lua_buffer_release(buffer);
        claw_lua_runtime_check_interrupt(L);
    }
    if (err != ESP_OK) {
        claw_lua_buffer_release(buffer);
        return audio_error(L, err, "decode_error");
    }
    lua_pushlstring(L, claw_lua_buffer_data(buffer), read); lua_pushboolean(L, eof);
    claw_lua_buffer_release(buffer);
    return 2;
}

static int reader_read_all(lua_State *L)
{
    audio_reader_handle_t d = check_reader(L)->reader;
    lua_Integer max_arg = luaL_optinteger(L, 2, AUDIO_READER_DEFAULT_MAX_BYTES);
    luaL_argcheck(L, max_arg >= (lua_Integer)d->format.bytes_per_frame && max_arg <= INT32_MAX, 2, "invalid max_bytes");
    size_t maximum = (size_t)max_arg;
    size_t block = (size_t)d->format.sample_rate * AUDIO_PCM_BLOCK_MS / 1000 * d->format.bytes_per_frame;
    if (!block) {
        block = d->format.bytes_per_frame;
    }
    claw_lua_buffer_handle_t result = claw_lua_buffer_new(L);
    uint8_t *work = lua_newuserdata(L, block);
    size_t total = 0;
    bool eof = false;
    esp_err_t err = ESP_OK;
    while (!eof) {
        size_t read = 0;
        err = audio_reader_read_wait(L, d, work, block, CLAW_LUA_WAIT_INFINITE, &read, &eof);
        if (claw_lua_runtime_stop_requested(L)) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        if (err != ESP_OK) {
            break;
        }
        if (read > maximum - total) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        size_t capacity = claw_lua_buffer_capacity(result);
        if (total + read > capacity) {
            size_t next = capacity ? (capacity > maximum / 2 ? maximum : 2 * capacity) : (block < maximum ? block : maximum);
            if (next < total + read) {
                next = total + read;
            }
            err = claw_lua_buffer_resize(result, next);
            if (err != ESP_OK) {
                break;
            }
        }
        if (read) {
            memcpy((uint8_t *)claw_lua_buffer_data(result) + total, work, read);
        }
        total += read;
        if (claw_lua_runtime_stop_requested(L)) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
    }
    lua_pop(L, 1);
    if (err != ESP_OK) {
        claw_lua_buffer_release(result);
        claw_lua_runtime_check_interrupt(L);
        return audio_error(L, err, "decode_error");
    }
    claw_lua_runtime_check_interrupt(L);
    lua_pushinteger(L, (lua_Integer)total);
    return 2;
}

static int reader_seek(lua_State *L)
{
    audio_reader_handle_t d = check_reader(L)->reader;
    lua_Integer position = luaL_checkinteger(L, 2);
    luaL_argcheck(L, position >= 0, 2, "negative seek position");
    d->seeking = true;
    xSemaphoreGive(d->space);

    /* Try in-place seek on an active reader before falling back to engine recreation. */
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (d->playback) {
        err = audio_playback_pause(d->playback);
        if (err == ESP_OK) {
            xSemaphoreTake(d->lock, portMAX_DELAY);
            d->head = 0; d->used = 0; d->eof = false; d->error = ESP_OK;
            xSemaphoreGive(d->lock);
            err = audio_playback_seek(d->playback, (int64_t)position);
        }
        if (err == ESP_OK) {
            xSemaphoreTake(d->lock, portMAX_DELAY);
            d->state = AUDIO_PLAYER_PLAYING;
            d->seeking = false;
            xSemaphoreGive(d->lock);
            err = audio_playback_resume(d->playback);
        }
        if (err == ESP_OK) {
            audio_waiter_wake(&d->waiter);
            return audio_ok(L, ESP_OK, "decode_error");
        }
        d->seeking = true;
    }

    audio_playback_delete(d->playback); d->playback = NULL;
    xSemaphoreTake(d->lock, portMAX_DELAY);
    d->head = 0; d->used = 0; d->eof = false; d->error = ESP_OK;
    d->state = AUDIO_PLAYER_PREPARING;
    d->seeking = false;
    xSemaphoreGive(d->lock);
    const audio_playback_config_t config = {
        .output_format = {.sample_rate = d->format.sample_rate, .channels = d->format.channels, .bits = d->format.bits},
        .write = reader_write, .write_ctx = d, .event = reader_event, .event_ctx = d,
    };
    err = audio_playback_create(&config, &d->playback);
    if (err == ESP_OK) {
        err = audio_playback_play_at(d->playback, d->uri, (int64_t)position, false);
    }
    if (err != ESP_OK) {
        audio_playback_delete(d->playback); d->playback = NULL;
        xSemaphoreTake(d->lock, portMAX_DELAY);
        d->error = err;
        d->state = AUDIO_PLAYER_ERROR;
        xSemaphoreGive(d->lock);
    }
    audio_waiter_wake(&d->waiter);
    return audio_ok(L, err, "decode_error");
}

static int reader_info(lua_State *L)
{
    audio_reader_handle_t d = check_reader(L)->reader;
    lua_audio_push_format(L, &d->format);
    audio_set_count(L, "buffer_bytes", d->capacity);
    return 1;
}

static int reader_status(lua_State *L)
{
    audio_reader_handle_t d = check_reader(L)->reader;
    audio_playback_status_t status = {0};
    if (d->playback) {
        esp_err_t err = audio_playback_get_status(d->playback, &status);
        if (err != ESP_OK) {
            return audio_error(L, err, "decode_error");
        }
    }
    xSemaphoreTake(d->lock, portMAX_DELAY);
    audio_playback_state_t state = d->state;
    esp_err_t error = d->error;
    bool eof = d->eof && !d->used;
    size_t available = d->used;
    xSemaphoreGive(d->lock);
    lua_newtable(L);
    lua_pushstring(L, audio_playback_state_name(state)); lua_setfield(L, -2, "state");
    audio_set_bool(L, "eof", eof); audio_set_count(L, "available_bytes", available);
    audio_set_number(L, "position_ms", status.position_ms);
    if (status.duration_ms > 0) {
        audio_set_number(L, "duration_ms", status.duration_ms);
    }
    lua_pushstring(L, esp_err_to_name(error)); lua_setfield(L, -2, "last_error");
    if (status.source_format.sample_rate) {
        audio_format_t source = {.sample_rate = status.source_format.sample_rate, .channels = status.source_format.channels, .bits = status.source_format.bits};
        audio_format_complete(&source); lua_audio_push_format(L, &source);
        audio_set_number(L, "bitrate", status.bitrate); lua_setfield(L, -2, "music_info");
    }
    return 1;
}

static bool reader_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_reader_t *d = luaL_testudata(L, index, AUDIO_READER_META);
    if (!d) {
        return false;
    }
    *out = d->reader ? audio_reader_source(d->reader) : (claw_lua_wait_source_t) {
        .ops = &audio_closed_wait
    };
    return true;
}

void audio_register_reader(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"read", reader_read_string}, {"read_into", reader_read_into}, {"read_all", reader_read_all},
        {"seek", reader_seek}, {"info", reader_info}, {"status", reader_status}, {"close", reader_close}, {NULL, NULL},
    };
    static const claw_lua_wait_adapter_t wait = {.get_source = reader_get_source};
    audio_create_meta(L, AUDIO_READER_META, methods, reader_close, &wait);
}
