/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include "audio_playback.h"

#define AUDIO_PLAYER_EVENTS 8

typedef struct {
    uint32_t generation;
    audio_playback_state_t state;
    int64_t position_ms;
    esp_err_t error;
    audio_playback_error_t error_kind;
    int http_status;
    bool buffering;
} player_event_t;

typedef struct {
    audio_waiter_t waiter;
    claw_lua_event_queue_handle_t events;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t tap_lock;
    audio_service_handle_t owner;
    audio_output_handle_t output;
    audio_playback_handle_t playback;
    audio_tap_t *tap;
    audio_playback_status_t media;
    char *uri;
    uint32_t generation;
    bool admitted;
    _Atomic bool closing;
} native_player_t;

typedef struct {
    claw_lua_guard_t guard;
    native_player_t *player;
} lua_player_t;

static audio_tap_t *player_retain_tap(native_player_t *p)
{
    if (!p || !p->tap_lock) {
        return NULL;
    }
    xSemaphoreTake(p->tap_lock, portMAX_DELAY);
    audio_tap_t *tap = audio_tap_retain(p->tap);
    xSemaphoreGive(p->tap_lock);
    return tap;
}

static void player_reset_tap(native_player_t *p)
{
    audio_tap_t *tap = player_retain_tap(p);
    if (tap) {
        audio_tap_reset(tap);
        audio_tap_release(tap);
    }
}

static esp_err_t player_write(const void *pcm, size_t bytes, size_t *written, void *ctx)
{
    native_player_t *p = ctx;
    if (!written) {
        return ESP_ERR_INVALID_ARG;
    }
    *written = 0;
    if (atomic_load(&p->closing)) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t n = 0;
    esp_err_t err = audio_output_try_write(p->output, pcm, bytes, &n);
    if (err != ESP_OK) {
        return err;
    }
    if (n == 0) {
        return ESP_ERR_TIMEOUT;
    }
    audio_tap_t *tap = player_retain_tap(p);
    if (tap) {
        bool updated = false;
        audio_tap_push(tap, pcm, n, &updated);
        audio_tap_release(tap);
    }
    *written = n;
    return ESP_OK;
}

static esp_err_t player_drain(void *ctx)
{
    native_player_t *p = ctx;
    if (atomic_load(&p->closing)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = audio_output_finish(p->output);
    if (err != ESP_OK) {
        return err;
    }
    audio_mixer_track_status_t track = {0};
    err = audio_output_status(p->output, &track);
    if (err != ESP_OK) {
        return err;
    }
    if (track.last_error != ESP_OK) {
        return track.last_error;
    }
    return (track.queued_bytes > 0 || track.in_flight_bytes > 0) ? ESP_ERR_TIMEOUT : ESP_OK;
}

static void player_reset_sink(void *ctx)
{
    native_player_t *p = ctx;
    (void)audio_output_stop(p->output);
    player_reset_tap(p);
}

static void player_event(const audio_playback_status_t *status, void *ctx)
{
    native_player_t *p = ctx;
    if (!status || atomic_load(&p->closing)) {
        return;
    }
    xSemaphoreTake(p->lock, portMAX_DELAY);
    p->media = *status;
    player_event_t event = {
        .generation = p->generation,
        .state = status->state,
        .position_ms = status->position_ms,
        .error = status->last_error,
        .error_kind = status->error_kind,
        .http_status = status->http_status,
        .buffering = status->buffering,
    };
    if (p->events) {
        claw_lua_event_queue_push(p->events, &event);
    }
    xSemaphoreGive(p->lock);
    audio_waiter_wake(&p->waiter);
}

static bool player_terminal(void *ctx)
{
    native_player_t *p = ctx;
    xSemaphoreTake(p->lock, portMAX_DELAY);
    audio_playback_state_t st = p->media.state;
    bool ready = st == AUDIO_PLAYER_FINISHED || st == AUDIO_PLAYER_STOPPED ||
                 st == AUDIO_PLAYER_ERROR || atomic_load(&p->closing);
    xSemaphoreGive(p->lock);
    return ready;
}

static const claw_lua_wait_ops_t s_player_terminal = {
    .ready = player_terminal,
    .bind = audio_waiter_bind,
    .unbind = audio_waiter_unbind,
};

static native_player_t *check_player(lua_State *L)
{
    lua_player_t *lp = luaL_checkudata(L, 1, AUDIO_PLAYER_META);
    luaL_argcheck(L, lp->player != NULL, 1, "player is closed");
    return lp->player;
}

static void player_destroy(native_player_t *p)
{
    if (!p) {
        return;
    }
    atomic_store(&p->closing, true);
    audio_waiter_wake(&p->waiter);
    /* Join playback actor before tearing down output, tap, events, or quota. */
    audio_playback_delete(p->playback);
    p->playback = NULL;
    if (p->tap) {
        audio_tap_detach(p->tap);
        p->tap = NULL;
    }
    audio_output_delete(p->output);
    p->output = NULL;
    if (p->events) {
        claw_lua_event_queue_delete(p->events);
        p->events = NULL;
    }
    if (p->admitted) {
        audio_service_release(p->owner);
        p->admitted = false;
    }
    if (p->tap_lock) {
        vSemaphoreDelete(p->tap_lock);
        p->tap_lock = NULL;
    }
    if (p->lock) {
        vSemaphoreDelete(p->lock);
        p->lock = NULL;
    }
    free(p->uri);
    p->uri = NULL;
    free(p);
    p = NULL;
}

static void player_release(claw_lua_guard_t *guard)
{
    lua_player_t *lp = (lua_player_t *)guard;
    player_destroy(lp->player);
    lp->player = NULL;
    claw_lua_guard_detach(guard);
}

int lua_audio_player_close(lua_State *L)
{
    lua_player_t *lp = luaL_checkudata(L, 1, AUDIO_PLAYER_META);
    player_destroy(lp->player);
    lp->player = NULL;
    claw_lua_guard_detach(&lp->guard);
    return audio_ok(L, ESP_OK, "io_error");
}

int lua_audio_player_new(lua_State *L)
{
    audio_format_t format = audio_parse_format(L, 1, false, true);
    float gain = audio_option_number(L, 1, "gain", 1, 0, 2);

    lua_player_t *lp = lua_newuserdata(L, sizeof(*lp));
    memset(lp, 0, sizeof(*lp));
    luaL_setmetatable(L, AUDIO_PLAYER_META);
    claw_lua_guard_attach(L, &lp->guard, "audio.player", player_release);

    native_player_t *p = calloc(1, sizeof(*p));
    if (!p) {
        claw_lua_guard_detach(&lp->guard);
        return audio_error(L, ESP_ERR_NO_MEM, "no_memory");
    }
    p->waiter = (audio_waiter_t)AUDIO_WAITER_INIT();
    p->owner = claw_lua_module_context(L, "audio");
    p->lock = xSemaphoreCreateMutex();
    p->tap_lock = xSemaphoreCreateMutex();
    esp_err_t err = (p->lock && p->tap_lock) ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        claw_lua_event_queue_config_t qcfg = {
            .capacity = AUDIO_PLAYER_EVENTS,
            .item_size = sizeof(player_event_t),
            .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,
        };
        err = claw_lua_event_queue_create(NULL, &qcfg, &p->events);
    }
    if (err == ESP_OK) {
        err = audio_service_acquire(p->owner);
        p->admitted = err == ESP_OK;
    }
    if (err == ESP_OK) {
        err = audio_output_create(&format, gain, &p->output);
    }
    if (err == ESP_OK) {
        const audio_format_t *out_fmt = audio_output_format(p->output);
        const audio_playback_config_t cfg = {
            .output_format = {
                .sample_rate = out_fmt->sample_rate,
                .channels = out_fmt->channels,
                .bits = out_fmt->bits,
            },
            .write = player_write,
            .drain = player_drain,
            .reset_sink = player_reset_sink,
            .event = player_event,
            .user_ctx = p,
        };
        err = audio_playback_create(&cfg, &p->playback);
    }
    if (err != ESP_OK) {
        player_destroy(p);
        claw_lua_guard_detach(&lp->guard);
        return audio_error(L, err, "io_error");
    }
    lp->player = p;
    return 1;
}

int lua_audio_player_play(lua_State *L)
{
    native_player_t *p = check_player(L);
    const char *uri = audio_check_source(L, 2);
    bool wait = audio_option_boolean(L, 3, "wait", false);
    bool loop = audio_option_boolean(L, 3, "loop", false);
    lua_Integer start_ms = audio_option_integer(L, 3, "start_ms", 0, 0, INT32_MAX);
    luaL_argcheck(L, !wait || !loop, 3, "wait and loop are mutually exclusive");

    audio_http_opts_t http_opts;
    audio_parse_http_opts(L, 3, &http_opts);
    char *uri_copy = audio_uri_from_path(uri);
    if (!uri_copy) {
        audio_free_http_opts(&http_opts);
        return audio_error(L, ESP_ERR_NO_MEM, "no_memory");
    }

    xSemaphoreTake(p->lock, portMAX_DELAY);
    char *old_uri = p->uri;
    p->uri = uri_copy;
    p->generation++;
    xSemaphoreGive(p->lock);
    free(old_uri);

    const audio_playback_source_t source = {
        .uri = uri_copy,
        .start_ms = (int64_t)start_ms,
        .loop = loop,
        .timeout_ms = http_opts.timeout_ms,
        .headers = http_opts.headers,
        .header_count = http_opts.header_count,
    };
    esp_err_t err = audio_playback_play(p->playback, &source);
    audio_free_http_opts(&http_opts);

    if (err == ESP_OK && wait) {
        claw_lua_wait_source_t source_wait = {.ops = &s_player_terminal, .ctx = p};
        claw_lua_wait_one_try(L, &source_wait, CLAW_LUA_WAIT_INFINITE);
        xSemaphoreTake(p->lock, portMAX_DELAY);
        err = p->media.last_error;
        if (err == ESP_OK && p->media.state == AUDIO_PLAYER_ERROR) {
            err = ESP_FAIL;
        }
        xSemaphoreGive(p->lock);
    }
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "decode_error");
}

int lua_audio_player_stop(lua_State *L)
{
    native_player_t *p = check_player(L);
    esp_err_t err = audio_playback_stop(p->playback);
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "io_error");
}

int lua_audio_player_pause(lua_State *L)
{
    native_player_t *p = check_player(L);
    esp_err_t err = audio_playback_pause(p->playback);
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "io_error");
}

int lua_audio_player_resume(lua_State *L)
{
    native_player_t *p = check_player(L);
    esp_err_t err = audio_playback_resume(p->playback);
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "io_error");
}

static int player_seek(lua_State *L)
{
    native_player_t *p = check_player(L);
    lua_Integer position = luaL_checkinteger(L, 2);
    luaL_argcheck(L, position >= 0, 2, "negative seek position");
    esp_err_t err = audio_playback_seek(p->playback, (int64_t)position);
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "io_error");
}

static int player_info(lua_State *L)
{
    native_player_t *p = check_player(L);
    lua_audio_push_format(L, audio_output_format(p->output));
    return 1;
}

static int player_attach_tap(lua_State *L)
{
    native_player_t *p = check_player(L);
    audio_tap_t *next = NULL;
    if (!lua_isnoneornil(L, 2)) {
        next = audio_tap_check_arg(L, 2);
        luaL_argcheck(L, audio_format_equal(audio_output_format(p->output), audio_tap_format(next)),
                      2, "tap format must match player format");
    }
    xSemaphoreTake(p->tap_lock, portMAX_DELAY);
    bool unchanged = p->tap == next;
    xSemaphoreGive(p->tap_lock);
    if (unchanged) {
        return audio_ok(L, ESP_OK, "io_error");
    }
    if (next) {
        esp_err_t err = audio_tap_attach(next);
        if (err != ESP_OK) {
            return audio_error(L, err, "invalid_state");
        }
        audio_tap_reset(next);
    }
    xSemaphoreTake(p->tap_lock, portMAX_DELAY);
    audio_tap_t *prev = p->tap;
    p->tap = next;
    xSemaphoreGive(p->tap_lock);
    audio_tap_detach(prev);
    return audio_ok(L, ESP_OK, "io_error");
}

static int player_gain(lua_State *L)
{
    native_player_t *p = check_player(L);
    lua_Number gain = luaL_checknumber(L, 2);
    luaL_argcheck(L, isfinite(gain) && gain >= 0 && gain <= 2, 2, "gain must be 0..2");
    return audio_ok(L, audio_output_set_gain(p->output, gain), "io_error");
}

static int player_status(lua_State *L)
{
    native_player_t *p = check_player(L);
    audio_playback_status_t media = {0};
    if (audio_playback_get_status(p->playback, &media) != ESP_OK) {
        xSemaphoreTake(p->lock, portMAX_DELAY);
        media = p->media;
        xSemaphoreGive(p->lock);
    }
    audio_mixer_track_status_t track = {0};
    esp_err_t err = audio_output_status(p->output, &track);

    xSemaphoreTake(p->lock, portMAX_DELAY);
    uint32_t generation = p->generation;
    char *uri = p->uri ? strdup(p->uri) : NULL;
    xSemaphoreGive(p->lock);

    if (err != ESP_OK) {
        free(uri);
        return audio_error(L, err, "io_error");
    }
    lua_newtable(L);
    lua_pushstring(L, audio_playback_state_name(media.state));
    lua_setfield(L, -2, "state");
    audio_set_number(L, "generation", generation);
    audio_set_bool(L, "running", media.state >= AUDIO_PLAYER_PREPARING && media.state <= AUDIO_PLAYER_DRAINING);
    audio_set_bool(L, "loop", media.loop);
    audio_set_bool(L, "buffering", media.buffering);
    if (uri) {
        lua_pushstring(L, uri);
        lua_setfield(L, -2, "uri");
        free(uri);
    }
    audio_set_number(L, "position_ms", media.position_ms);
    if (media.duration_ms > 0) {
        audio_set_number(L, "duration_ms", media.duration_ms);
    }
    lua_pushstring(L, esp_err_to_name(media.last_error));
    lua_setfield(L, -2, "last_error");
    audio_push_playback_error_fields(L, media.error_kind, media.http_status);
    if (media.source_format.sample_rate) {
        audio_format_t fmt = {
            .sample_rate = media.source_format.sample_rate,
            .channels = media.source_format.channels,
            .bits = media.source_format.bits,
        };
        audio_format_complete(&fmt);
        lua_audio_push_format(L, &fmt);
        audio_set_number(L, "bitrate", media.bitrate);
        lua_setfield(L, -2, "music_info");
    }
    lua_newtable(L);
    audio_set_count(L, "queued_bytes", track.queued_bytes);
    audio_set_count(L, "in_flight_bytes", track.in_flight_bytes);
    audio_set_count(L, "consumed_frames", track.consumed_frames);
    audio_set_count(L, "missing_frames", track.missing_frames);
    lua_pushstring(L, esp_err_to_name(track.last_error));
    lua_setfield(L, -2, "last_error");
    lua_setfield(L, -2, "track");
    return 1;
}

int lua_audio_player_poll(lua_State *L)
{
    native_player_t *p = check_player(L);
    player_event_t event;
    if (!p->events || !claw_lua_event_queue_pop(p->events, &event)) {
        lua_pushboolean(L, false);
        return 1;
    }
    lua_newtable(L);
    audio_set_number(L, "generation", event.generation);
    audio_set_number(L, "position_ms", event.position_ms);
    audio_set_bool(L, "buffering", event.buffering);
    lua_pushstring(L, audio_playback_state_name(event.state));
    lua_setfield(L, -2, "state");
    if (event.error != ESP_OK) {
        lua_pushstring(L, esp_err_to_name(event.error));
        lua_setfield(L, -2, "last_error");
    }
    audio_push_playback_error_fields(L, event.error_kind, event.http_status);
    return 1;
}

static bool player_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_player_t *lp = luaL_testudata(L, index, AUDIO_PLAYER_META);
    if (!lp) {
        return false;
    }
    *out = (lp->player && lp->player->events) ? claw_lua_event_queue_source(lp->player->events) : (claw_lua_wait_source_t) {
        .ops = &audio_closed_wait
    };
    return true;
}

void audio_register_player(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"play", lua_audio_player_play},
        {"stop", lua_audio_player_stop},
        {"pause", lua_audio_player_pause},
        {"resume", lua_audio_player_resume},
        {"seek", player_seek},
        {"set_gain", player_gain},
        {"info", player_info},
        {"attach_tap", player_attach_tap},
        {"status", player_status},
        {"poll", lua_audio_player_poll},
        {"close", lua_audio_player_close},
        {NULL, NULL},
    };
    static const claw_lua_wait_adapter_t wait = {.get_source = player_get_source};
    audio_create_meta(L, AUDIO_PLAYER_META, methods, lua_audio_player_close, &wait);
}
