/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"
#include "audio_playback.h"

#define AUDIO_PLAYER_EVENTS 8
#define AUDIO_PLAYER_CONTROL_STACK 4096
#define AUDIO_PLAYER_CONTROL_PRIORITY 5
#define AUDIO_PLAYER_WRITE_RETRY_MS 5

typedef enum {
    PLAYER_IDLE, PLAYER_PREPARING, PLAYER_PLAYING, PLAYER_PAUSED, PLAYER_DRAINING, PLAYER_STOPPED, PLAYER_FINISHED, PLAYER_ERROR,
} player_state_t;

typedef struct {
    uint32_t generation;
    player_state_t state;
    int64_t position_ms;
    esp_err_t error;
    bool buffering;
} player_event_t;

typedef struct {
    audio_waiter_t waiter;
    SemaphoreHandle_t control;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t tap_lock;
    SemaphoreHandle_t wake;
    SemaphoreHandle_t done;
    claw_lua_event_queue_handle_t events;
    audio_service_handle_t owner;
    audio_playback_handle_t playback;
    audio_output_handle_t output;
    audio_tap_t *tap;
    audio_playback_status_t media;
    char *uri;
    player_state_t state;
    uint32_t engine_generation;
    esp_err_t error;
    bool loop;
    bool buffering;
    bool source_done;
    bool pause_pending;
    bool started;
    bool admitted;
    _Atomic bool closing;
    _Atomic bool seeking;
    _Atomic bool accepting;
    _Atomic bool draining;
    _Atomic uint32_t generation;
} native_player_t;

typedef struct {
    claw_lua_guard_t guard;
    native_player_t *player;
} lua_player_t;

static const char *player_state_name(player_state_t state)
{
    static const char *const names[] = {"idle", "preparing", "playing", "paused", "draining", "stopped", "finished", "error"};
    return (unsigned)state < sizeof(names) / sizeof(names[0]) ? names[state] : "error";
}

static void player_wake(void *ctx)
{
    native_player_t *p = ctx;
    if (atomic_load(&p->draining)) {
        xSemaphoreGive(p->wake);
    }
}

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

/* The state lock never spans media control, sink operations or Lua allocation. */
static void player_publish(native_player_t *p, player_state_t state, esp_err_t error)
{
    xSemaphoreTake(p->lock, portMAX_DELAY);
    p->state = state; p->error = error;
    if (state != PLAYER_PREPARING && state != PLAYER_PLAYING) {
        p->buffering = false;
    }
    player_event_t event = {.generation = p->engine_generation, .state = state, .position_ms = p->media.position_ms, .error = error, .buffering = p->buffering};
    claw_lua_event_queue_push(p->events, &event);
    xSemaphoreGive(p->lock);
    audio_waiter_wake(&p->waiter);
}

static void player_publish_if_changed(native_player_t *p, player_state_t state, esp_err_t error)
{
    bool changed = false;
    xSemaphoreTake(p->lock, portMAX_DELAY);
    if (p->state != state || p->error != error) {
        p->state = state;
        p->error = error;
        player_event_t event = {.generation = p->engine_generation, .state = state, .position_ms = p->media.position_ms, .error = error, .buffering = p->buffering};
        claw_lua_event_queue_push(p->events, &event);
        changed = true;
    }
    xSemaphoreGive(p->lock);
    if (changed) {
        audio_waiter_wake(&p->waiter);
    }
}

static esp_err_t player_write(const void *pcm, size_t bytes, void *ctx)
{
    native_player_t *p = ctx;
    size_t offset = 0;
    while (offset < bytes) {
        if (!p->accepting || p->closing) {
            return ESP_ERR_INVALID_STATE;
        }
        if (p->seeking) {
            return ESP_OK;
        }
        size_t n = 0;
        esp_err_t err = audio_output_try_write(p->output, (const uint8_t *)pcm + offset, bytes - offset, &n);
        if (err != ESP_OK) {
            return err;
        }
        if (n > 0) {
            audio_tap_t *tap = player_retain_tap(p);
            if (tap) {
                bool updated = false;
                audio_tap_push(tap, (const uint8_t *)pcm + offset, n, &updated);
                audio_tap_release(tap);
            }
            offset += n;
        } else {
            vTaskDelay(pdMS_TO_TICKS(AUDIO_PLAYER_WRITE_RETRY_MS));
        }
    }
    return ESP_OK;
}

static void player_event(const audio_playback_status_t *status, void *ctx)
{
    native_player_t *p = ctx;
    bool state_changed = false;
    bool wake_ctrl = false;
    xSemaphoreTake(p->lock, portMAX_DELAY);
    if (!p->closing && p->accepting && p->generation == p->engine_generation) {
        if (status->state == AUDIO_PLAYER_ERROR) {
            p->buffering = false;
            if (p->error == ESP_OK) {
                p->error = status->last_error ? status->last_error : ESP_FAIL;
            }
            wake_ctrl = true;
        } else if (!p->seeking) {
            if (status->state == AUDIO_PLAYER_FINISHED) {
                p->buffering = false;
                p->source_done = true;
                wake_ctrl = true;
            } else if (status->state == AUDIO_PLAYER_STOPPED) {
                p->buffering = false;
                if (!p->source_done && p->error == ESP_OK) {
                    p->error = ESP_ERR_INVALID_STATE;
                    wake_ctrl = true;
                }
            } else {
                if (p->buffering != status->buffering) {
                    p->buffering = status->buffering;
                    state_changed = true;
                }
                if (status->state == AUDIO_PLAYER_PLAYING) {
                    if (p->pause_pending) {
                        wake_ctrl = true;
                    } else if (p->state == PLAYER_PREPARING || p->state == PLAYER_PAUSED) {
                        p->state = PLAYER_PLAYING;
                        state_changed = true;
                    }
                } else if (status->state == AUDIO_PLAYER_PAUSED) {
                    if (p->state != PLAYER_PAUSED) {
                        p->state = PLAYER_PAUSED;
                        state_changed = true;
                    }
                }
            }
        }
        if (state_changed) {
            player_event_t event = {.generation = p->engine_generation, .state = p->state, .position_ms = p->media.position_ms, .error = p->error, .buffering = p->buffering};
            claw_lua_event_queue_push(p->events, &event);
        }
    }
    xSemaphoreGive(p->lock);
    if (wake_ctrl) {
        xSemaphoreGive(p->wake);
    }
    if (state_changed || wake_ctrl) {
        audio_waiter_wake(&p->waiter);
    }
}

static void player_drop_engine(native_player_t *p)
{
    p->accepting = false;
    p->draining = false;
    /* Deinit joins callbacks; events from the previous URI cannot enter the next generation. */
    audio_playback_delete(p->playback); p->playback = NULL;
}

/* Caller owns control. The decoder and output have no concurrent producers here. */
static esp_err_t player_begin(native_player_t *p, uint32_t generation, int64_t position, bool start_paused)
{
    if (p->closing || p->generation != generation) {
        return ESP_ERR_INVALID_STATE;
    }
    player_drop_engine(p);
    p->seeking = false;
    xSemaphoreTake(p->lock, portMAX_DELAY);
    p->engine_generation = generation;
    p->source_done = false;
    p->buffering = false;
    p->error = ESP_OK;
    p->pause_pending = start_paused;
    p->media = (audio_playback_status_t) {
        .position_ms = position
    };
    xSemaphoreGive(p->lock);
    esp_err_t err = audio_output_stop(p->output);
    if (err != ESP_OK) {
        return err;
    }
    player_reset_tap(p);
    const audio_format_t *format = audio_output_format(p->output);
    const audio_playback_config_t cfg = {
        .output_format = {.sample_rate = format->sample_rate, .channels = format->channels, .bits = format->bits},
        .write = player_write, .write_ctx = p, .event = player_event, .event_ctx = p,
    };
    err = audio_playback_create(&cfg, &p->playback);
    if (err != ESP_OK) {
        return err;
    }
    if (p->closing || p->generation != generation) {
        player_drop_engine(p);
        return ESP_ERR_INVALID_STATE;
    }
    player_publish(p, PLAYER_PREPARING, ESP_OK);
    p->accepting = true;
    err = audio_playback_play_at(p->playback, p->uri, position, false);
    if (err != ESP_OK) {
        player_drop_engine(p);
    }
    return err;
}

static void player_control_task(void *ctx)
{
    native_player_t *p = ctx;
    while (!p->closing) {
        xSemaphoreTake(p->wake, portMAX_DELAY);
        if (p->closing) {
            break;
        }
        xSemaphoreTake(p->control, portMAX_DELAY);
        xSemaphoreTake(p->lock, portMAX_DELAY);
        bool eos = p->source_done;
        bool loop = p->loop;
        bool pause_pending = p->pause_pending;
        esp_err_t err = p->error;
        uint32_t generation = p->generation;
        player_state_t state = p->state;
        xSemaphoreGive(p->lock);
        bool pending = false;
        if (p->accepting && !p->closing && pause_pending && err == ESP_OK) {
            audio_playback_status_t media;
            if (p->playback && audio_playback_get_status(p->playback, &media) == ESP_OK && media.state == AUDIO_PLAYER_PLAYING) {
                err = audio_playback_pause(p->playback);
                xSemaphoreTake(p->lock, portMAX_DELAY);
                p->pause_pending = false;
                xSemaphoreGive(p->lock);
                if (err == ESP_OK) {
                    player_publish_if_changed(p, PLAYER_PAUSED, ESP_OK);
                }
            }
        }
        if (p->accepting && !p->closing && (eos || err != ESP_OK)) {
            if (eos && err == ESP_OK) {
                p->draining = true;
                if (state != PLAYER_DRAINING) {
                    player_publish(p, PLAYER_DRAINING, ESP_OK);
                }
                audio_playback_status_t media;
                if (p->playback && audio_playback_get_status(p->playback, &media) == ESP_OK) {
                    xSemaphoreTake(p->lock, portMAX_DELAY); p->media = media; xSemaphoreGive(p->lock);
                }
                err = audio_output_finish(p->output);
                pending = err == ESP_ERR_TIMEOUT;
                audio_mixer_track_status_t track;
                esp_err_t checked = audio_output_status(p->output, &track);
                if (checked != ESP_OK || track.last_error != ESP_OK) {
                    err = checked != ESP_OK ? checked : track.last_error;
                    pending = false;
                } else if (err == ESP_OK && (track.queued_bytes || track.in_flight_bytes)) {
                    err = ESP_ERR_TIMEOUT;
                    pending = true;
                }
                if (err == ESP_OK && p->generation == generation && !p->closing) {
                    p->draining = false;
                    if (loop) {
                        err = player_begin(p, generation, 0, false);
                    } else {
                        p->accepting = false;
                        player_publish(p, PLAYER_FINISHED, ESP_OK);
                    }
                }
            }
            if (err != ESP_OK && !pending && p->generation == generation && !p->closing) {
                player_drop_engine(p);
                audio_output_stop(p->output);
                player_publish(p, PLAYER_ERROR, err);
            }
        }
        xSemaphoreGive(p->control);
    }
    xSemaphoreGive(p->done);
    vTaskDelete(NULL);
}

static bool player_terminal(void *ctx)
{
    native_player_t *p = ctx;
    xSemaphoreTake(p->lock, portMAX_DELAY);
    bool ready = p->state == PLAYER_FINISHED || p->state == PLAYER_STOPPED || p->state == PLAYER_ERROR || p->closing;
    xSemaphoreGive(p->lock);
    return ready;
}

static const claw_lua_wait_ops_t s_player_terminal = {.ready = player_terminal, .bind = audio_waiter_bind, .unbind = audio_waiter_unbind};

static void player_delete(native_player_t *p)
{
    if (!p) {
        return;
    }
    p->closing = true; p->accepting = false; p->generation++;
    if (p->wake) {
        xSemaphoreGive(p->wake);
    }
    if (p->started) {
        xSemaphoreTake(p->done, portMAX_DELAY);
        p->started = false;
    }
    player_drop_engine(p);
    if (p->tap) {
        audio_tap_detach(p->tap);
        p->tap = NULL;
    }
    audio_output_delete(p->output); p->output = NULL;
    claw_lua_event_queue_delete(p->events); p->events = NULL;
    if (p->admitted) {
        audio_service_release(p->owner);
        p->admitted = false;
    }
    if (p->done) {
        vSemaphoreDelete(p->done);
        p->done = NULL;
    }
    if (p->wake) {
        vSemaphoreDelete(p->wake);
        p->wake = NULL;
    }
    if (p->tap_lock) {
        vSemaphoreDelete(p->tap_lock);
        p->tap_lock = NULL;
    }
    if (p->lock) {
        vSemaphoreDelete(p->lock);
        p->lock = NULL;
    }
    if (p->control) {
        vSemaphoreDelete(p->control);
        p->control = NULL;
    }
    free(p->uri); p->uri = NULL;
    free(p); p = NULL;
}

static esp_err_t player_create(audio_service_handle_t owner, const audio_format_t *format, float gain, native_player_t **out)
{
    *out = NULL;
    native_player_t *p = calloc(1, sizeof(*p));
    if (!p) {
        return ESP_ERR_NO_MEM;
    }
    p->waiter = (audio_waiter_t)AUDIO_WAITER_INIT(); p->owner = owner;
    p->control = xSemaphoreCreateMutex(); p->lock = xSemaphoreCreateMutex(); p->tap_lock = xSemaphoreCreateMutex();
    p->wake = xSemaphoreCreateBinary(); p->done = xSemaphoreCreateBinary();
    esp_err_t err = p->control && p->lock && p->tap_lock && p->wake && p->done ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = audio_service_acquire(owner);
        p->admitted = err == ESP_OK;
    }
    claw_lua_event_queue_config_t events = {.capacity = AUDIO_PLAYER_EVENTS, .item_size = sizeof(player_event_t), .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST};
    if (err == ESP_OK) {
        err = claw_lua_event_queue_create(NULL, &events, &p->events);
    }
    if (err == ESP_OK) {
        err = audio_output_create(format, gain, &p->output);
    }
    if (err == ESP_OK) {
        err = audio_output_set_notify(p->output, player_wake, p);
    }
    if (err == ESP_OK) {
        if (xTaskCreate(player_control_task, "audio/control", AUDIO_PLAYER_CONTROL_STACK, p, AUDIO_PLAYER_CONTROL_PRIORITY, NULL) != pdPASS) {
            err = ESP_ERR_NO_MEM;
        } else {
            p->started = true;
        }
    }
    if (err != ESP_OK) {
        player_delete(p);
        return err;
    }
    *out = p;
    return ESP_OK;
}

static lua_player_t *check_player(lua_State *L)
{
    lua_player_t *p = luaL_checkudata(L, 1, AUDIO_PLAYER_META);
    luaL_argcheck(L, p->player != NULL, 1, "player is closed");
    return p;
}

static void player_release(claw_lua_guard_t *guard)
{
    lua_player_t *p = (lua_player_t *)guard;
    player_delete(p->player); p->player = NULL;
    claw_lua_guard_detach(guard);
}

int lua_audio_player_close(lua_State *L)
{
    player_release(&((lua_player_t *)luaL_checkudata(L, 1, AUDIO_PLAYER_META))->guard);
    return audio_ok(L, ESP_OK, "io_error");
}

int lua_audio_player_new(lua_State *L)
{
    audio_format_t format = audio_parse_format(L, 1, false, true);
    float gain = audio_option_number(L, 1, "gain", 1, 0, 2);
    lua_player_t *p = lua_newuserdata(L, sizeof(*p)); memset(p, 0, sizeof(*p));
    luaL_setmetatable(L, AUDIO_PLAYER_META);
    claw_lua_guard_attach(L, &p->guard, "audio.player", player_release);
    esp_err_t err = player_create(claw_lua_module_context(L, "audio"), &format, gain, &p->player);
    return err == ESP_OK ? 1 : audio_error(L, err, "io_error");
}

int lua_audio_player_play(lua_State *L)
{
    native_player_t *p = check_player(L)->player;
    const char *uri = audio_check_source(L, 2);
    bool wait = audio_option_boolean(L, 3, "wait", false);
    bool loop = audio_option_boolean(L, 3, "loop", false);
    lua_Integer start_ms = audio_option_integer(L, 3, "start_ms", 0, 0, INT32_MAX);
    luaL_argcheck(L, !wait || !loop, 3, "wait and loop are mutually exclusive");
    char *copy = audio_uri_from_path(uri);
    if (!copy) {
        return audio_error(L, ESP_ERR_NO_MEM, "no_memory");
    }
    p->accepting = false;
    uint32_t generation = ++p->generation;
    xSemaphoreTake(p->control, portMAX_DELAY);
    player_drop_engine(p);
    free(p->uri); p->uri = copy;
    xSemaphoreTake(p->lock, portMAX_DELAY); p->loop = loop; p->engine_generation = generation; xSemaphoreGive(p->lock);
    esp_err_t err = player_begin(p, generation, start_ms, false);
    if (err != ESP_OK) {
        player_publish(p, PLAYER_ERROR, err);
    }
    xSemaphoreGive(p->control);
    if (err == ESP_OK && wait) {
        claw_lua_wait_source_t source = {.ops = &s_player_terminal, .ctx = p};
        claw_lua_wait_one_try(L, &source, CLAW_LUA_WAIT_INFINITE);
        xSemaphoreTake(p->lock, portMAX_DELAY); err = p->error; xSemaphoreGive(p->lock);
    }
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "decode_error");
}

int lua_audio_player_stop(lua_State *L)
{
    native_player_t *p = check_player(L)->player;
    p->accepting = false;
    p->draining = false;
    p->seeking = false;
    uint32_t generation = ++p->generation;
    xSemaphoreTake(p->control, portMAX_DELAY);
    player_drop_engine(p);
    player_reset_tap(p);
    free(p->uri); p->uri = NULL;
    esp_err_t err = audio_output_stop(p->output);
    xSemaphoreTake(p->lock, portMAX_DELAY);
    p->loop = false; p->buffering = false; p->source_done = false; p->pause_pending = false; p->engine_generation = generation;
    xSemaphoreGive(p->lock);
    player_publish(p, err == ESP_OK ? PLAYER_STOPPED : PLAYER_ERROR, err);
    xSemaphoreGive(p->control);
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "io_error");
}

static int player_pause_resume(lua_State *L, bool pause)
{
    native_player_t *p = check_player(L)->player;
    xSemaphoreTake(p->control, portMAX_DELAY);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (p->playback && p->accepting) {
        if (!pause) {
            xSemaphoreTake(p->lock, portMAX_DELAY);
            p->pause_pending = false;
            xSemaphoreGive(p->lock);
        }
        err = pause ? audio_playback_pause(p->playback) : audio_playback_resume(p->playback);
    }
    if (err == ESP_OK) {
        player_publish_if_changed(p, pause ? PLAYER_PAUSED : PLAYER_PLAYING, ESP_OK);
    }
    xSemaphoreGive(p->control);
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "io_error");
}

int lua_audio_player_pause(lua_State *L)
{
    return player_pause_resume(L, true);
}
int lua_audio_player_resume(lua_State *L)
{
    return player_pause_resume(L, false);
}

static int player_seek(lua_State *L)
{
    native_player_t *p = check_player(L)->player;
    lua_Integer position = luaL_checkinteger(L, 2);
    luaL_argcheck(L, position >= 0, 2, "negative seek position");
    xSemaphoreTake(p->control, portMAX_DELAY);
    xSemaphoreTake(p->lock, portMAX_DELAY);
    bool can_seek = p->uri != NULL && p->state != PLAYER_IDLE && p->state != PLAYER_STOPPED;
    player_state_t state = p->state;
    bool pause_pending = p->pause_pending;
    bool paused = state == PLAYER_PAUSED || pause_pending;
    xSemaphoreGive(p->lock);
    if (!can_seek) {
        xSemaphoreGive(p->control);
        claw_lua_runtime_check_interrupt(L);
        return audio_ok(L, ESP_ERR_INVALID_STATE, "io_error");
    }

    /* Prefer in-place seek when the playback pipeline is active; fall back to reopen on failure. */
    if (p->playback && p->accepting && !pause_pending && !p->draining &&
            (state == PLAYER_PLAYING || state == PLAYER_PAUSED)) {
        p->seeking = true;
        esp_err_t inplace_err = state == PLAYER_PLAYING ? audio_playback_pause(p->playback) : ESP_OK;
        if (inplace_err == ESP_OK) {
            inplace_err = audio_output_stop(p->output);
        }
        if (inplace_err == ESP_OK) {
            inplace_err = audio_playback_seek(p->playback, (int64_t)position);
        }
        if (inplace_err == ESP_OK) {
            xSemaphoreTake(p->lock, portMAX_DELAY);
            p->source_done = false;
            p->buffering = false;
            p->media.position_ms = (int64_t)position;
            xSemaphoreGive(p->lock);
            p->seeking = false;
            player_reset_tap(p);
            if (state == PLAYER_PLAYING) {
                inplace_err = audio_playback_resume(p->playback);
            }
            if (inplace_err == ESP_OK) {
                xSemaphoreGive(p->control);
                audio_waiter_wake(&p->waiter);
                claw_lua_runtime_check_interrupt(L);
                return audio_ok(L, ESP_OK, "io_error");
            }
        }
        p->seeking = false;
    }

    p->accepting = false;
    uint32_t generation = ++p->generation;
    esp_err_t err = player_begin(p, generation, position, paused);
    if (err != ESP_OK) {
        player_drop_engine(p);
        audio_output_stop(p->output);
        xSemaphoreTake(p->lock, portMAX_DELAY); p->engine_generation = generation; p->pause_pending = false; xSemaphoreGive(p->lock);
        player_publish(p, PLAYER_ERROR, err);
    }
    xSemaphoreGive(p->control);
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "io_error");
}

static int player_info(lua_State *L)
{
    native_player_t *p = check_player(L)->player;
    lua_audio_push_format(L, audio_output_format(p->output));
    return 1;
}

static int player_attach_tap(lua_State *L)
{
    native_player_t *p = check_player(L)->player;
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
    native_player_t *p = check_player(L)->player;
    lua_Number gain = luaL_checknumber(L, 2);
    luaL_argcheck(L, isfinite(gain) && gain >= 0 && gain <= 2, 2, "gain must be 0..2");
    return audio_ok(L, audio_output_set_gain(p->output, gain), "io_error");
}

static int player_status(lua_State *L)
{
    native_player_t *p = check_player(L)->player;
    if (xSemaphoreTake(p->control, pdMS_TO_TICKS(20)) == pdTRUE) {
        audio_playback_status_t media;
        if (p->playback && audio_playback_get_status(p->playback, &media) == ESP_OK) {
            xSemaphoreTake(p->lock, portMAX_DELAY); p->media = media; xSemaphoreGive(p->lock);
        }
        xSemaphoreGive(p->control);
    }
    audio_mixer_track_status_t track;
    esp_err_t err = audio_output_status(p->output, &track);
    xSemaphoreTake(p->lock, portMAX_DELAY);
    audio_playback_status_t media = p->media; player_state_t state = p->state; esp_err_t error = p->error; bool loop = p->loop; bool buffering = p->buffering; uint32_t generation = p->generation;
    xSemaphoreGive(p->lock);
    if (err != ESP_OK) {
        return audio_error(L, err, "io_error");
    }
    lua_newtable(L);
    lua_pushstring(L, player_state_name(state)); lua_setfield(L, -2, "state");
    audio_set_number(L, "generation", generation);
    audio_set_bool(L, "running", state >= PLAYER_PREPARING && state <= PLAYER_DRAINING);
    audio_set_bool(L, "loop", loop);
    audio_set_bool(L, "buffering", buffering);
    audio_set_number(L, "position_ms", media.position_ms);
    if (media.duration_ms > 0) {
        audio_set_number(L, "duration_ms", media.duration_ms);
    }
    lua_pushstring(L, esp_err_to_name(error)); lua_setfield(L, -2, "last_error");
    if (media.source_format.sample_rate) {
        audio_format_t fmt = {.sample_rate = media.source_format.sample_rate, .channels = media.source_format.channels, .bits = media.source_format.bits};
        audio_format_complete(&fmt); lua_audio_push_format(L, &fmt);
        audio_set_number(L, "bitrate", media.bitrate); lua_setfield(L, -2, "music_info");
    }
    lua_newtable(L);
    audio_set_count(L, "queued_bytes", track.queued_bytes); audio_set_count(L, "in_flight_bytes", track.in_flight_bytes);
    audio_set_count(L, "consumed_frames", track.consumed_frames); audio_set_count(L, "missing_frames", track.missing_frames);
    lua_pushstring(L, esp_err_to_name(track.last_error)); lua_setfield(L, -2, "last_error");
    lua_setfield(L, -2, "track");
    return 1;
}

int lua_audio_player_poll(lua_State *L)
{
    native_player_t *p = check_player(L)->player;
    player_event_t event;
    if (!claw_lua_event_queue_pop(p->events, &event)) {
        lua_pushboolean(L, false);
        return 1;
    }
    lua_newtable(L);
    audio_set_number(L, "generation", event.generation); audio_set_number(L, "position_ms", event.position_ms);
    audio_set_bool(L, "buffering", event.buffering);
    lua_pushstring(L, player_state_name(event.state)); lua_setfield(L, -2, "state");
    if (event.error != ESP_OK) {
        lua_pushstring(L, esp_err_to_name(event.error));
        lua_setfield(L, -2, "last_error");
    }
    return 1;
}

static bool player_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_player_t *p = luaL_testudata(L, index, AUDIO_PLAYER_META);
    if (!p) {
        return false;
    }
    *out = p->player ? claw_lua_event_queue_source(p->player->events) : (claw_lua_wait_source_t) {
        .ops = &audio_closed_wait
    };
    return true;
}

void audio_register_player(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"play", lua_audio_player_play}, {"stop", lua_audio_player_stop}, {"pause", lua_audio_player_pause}, {"resume", lua_audio_player_resume},
        {"seek", player_seek}, {"set_gain", player_gain}, {"info", player_info}, {"attach_tap", player_attach_tap},
        {"status", player_status}, {"poll", lua_audio_player_poll}, {"close", lua_audio_player_close}, {NULL, NULL},
    };
    static const claw_lua_wait_adapter_t wait = {.get_source = player_get_source};
    audio_create_meta(L, AUDIO_PLAYER_META, methods, lua_audio_player_close, &wait);
}
