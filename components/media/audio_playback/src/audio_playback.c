/* SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */

#include "audio_playback.h"
#include "audio_pipeline.h"
#include "audio_source.h"
#include "audio_url.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_audio_dec_default.h"
#include "esp_extractor_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "media_lib_adapter.h"
#include "sdkconfig.h"

static const char *TAG = "audio_playback";

#if defined(CONFIG_AUDIO_DECODER_FLAC_SUPPORT) || defined(CONFIG_AUDIO_DECODER_OPUS_SUPPORT)
#define AUDIO_PLAYBACK_ACTOR_STACK  (32U * 1024U)
#else
#define AUDIO_PLAYBACK_ACTOR_STACK  (16U * 1024U)
#endif
#define AUDIO_PLAYBACK_ACTOR_PRIO   5U
#define AUDIO_PLAYBACK_WRITE_MS     5U
#define AUDIO_PLAYBACK_DRAIN_MS     10U

typedef enum {
    CMD_NONE = 0,
    CMD_PLAY,
    CMD_STOP,
    CMD_PAUSE,
    CMD_RESUME,
    CMD_SEEK,
    CMD_DELETE,
} actor_cmd_type_t;

typedef struct {
    char *uri;
    int64_t start_ms;
    bool loop;
    uint32_t timeout_ms;
    audio_playback_header_t *headers;
    size_t header_count;
} saved_source_t;

typedef struct {
    actor_cmd_type_t type;
    saved_source_t source;
    int64_t position_ms;
    esp_err_t result;
} actor_cmd_t;

struct audio_playback_t {
    audio_playback_config_t config;
    audio_pipeline_t *pipeline;
    audio_source_t *active_source;
    saved_source_t current_desc;
    audio_playback_status_t status;
    SemaphoreHandle_t state_lock;
    SemaphoreHandle_t cmd_lock;
    SemaphoreHandle_t cmd_notify;
    SemaphoreHandle_t cmd_done;
    SemaphoreHandle_t actor_done;
    actor_cmd_t pending_cmd;
    _Atomic bool has_cmd;
    _Atomic bool abort_req;
    bool actor_started;
};

static bool s_defaults_ready;
static StaticSemaphore_t s_global_init_lock_storage;
static SemaphoreHandle_t s_global_init_lock;
static portMUX_TYPE s_global_init_guard = portMUX_INITIALIZER_UNLOCKED;

static SemaphoreHandle_t global_init_lock_get(void)
{
    taskENTER_CRITICAL(&s_global_init_guard);
    if (!s_global_init_lock) {
        s_global_init_lock = xSemaphoreCreateMutexStatic(&s_global_init_lock_storage);
    }
    SemaphoreHandle_t lock = s_global_init_lock;
    taskEXIT_CRITICAL(&s_global_init_guard);
    return lock;
}

esp_err_t audio_playback_init(void)
{
    SemaphoreHandle_t lock = global_init_lock_get();
    if (!lock) {
        ESP_LOGE(TAG, "Create media init lock failed");
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    if (s_defaults_ready) {
        xSemaphoreGive(lock);
        return ESP_OK;
    }

    esp_err_t err = ESP_OK;
    if (media_lib_add_default_adapter() != ESP_OK ||
            esp_extractor_register_default() != ESP_EXTRACTOR_ERR_OK ||
            esp_audio_dec_register_default() != ESP_AUDIO_ERR_OK) {
        err = ESP_FAIL;
    } else {
        s_defaults_ready = true;
    }
    xSemaphoreGive(lock);
    return err;
}

static void free_saved_source(saved_source_t *s)
{
    if (!s) {
        return;
    }
    free(s->uri);
    s->uri = NULL;
    if (s->headers) {
        for (size_t i = 0; i < s->header_count; i++) {
            free((void *)s->headers[i].name);
            free((void *)s->headers[i].value);
        }
        free(s->headers);
        s->headers = NULL;
    }
    s->header_count = 0;
}

static esp_err_t copy_saved_source(saved_source_t *dst, const audio_playback_source_t *src)
{
    memset(dst, 0, sizeof(*dst));
    if (!src || !src->uri || !src->uri[0] || src->start_ms < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    dst->uri = strdup(src->uri);
    if (!dst->uri) {
        return ESP_ERR_NO_MEM;
    }
    dst->start_ms = src->start_ms;
    dst->loop = src->loop;
    dst->timeout_ms = src->timeout_ms;
    if (src->header_count > 0) {
        if (!src->headers) {
            free_saved_source(dst);
            return ESP_ERR_INVALID_ARG;
        }
        dst->headers = calloc(src->header_count, sizeof(*dst->headers));
        if (!dst->headers) {
            free_saved_source(dst);
            return ESP_ERR_NO_MEM;
        }
        dst->header_count = src->header_count;
        for (size_t i = 0; i < src->header_count; i++) {
            if (!src->headers[i].name || !src->headers[i].name[0] || !src->headers[i].value) {
                free_saved_source(dst);
                return ESP_ERR_INVALID_ARG;
            }
            char *name = strdup(src->headers[i].name);
            char *val = strdup(src->headers[i].value);
            if (!name || !val) {
                free(name);
                free(val);
                free_saved_source(dst);
                return ESP_ERR_NO_MEM;
            }
            dst->headers[i].name = name;
            dst->headers[i].value = val;
        }
    }
    return ESP_OK;
}

static esp_err_t create_source_from_saved(const saved_source_t *desc, audio_source_t **out)
{
    if (audio_url_is_http(desc->uri)) {
        const audio_playback_source_t src = {
            .uri = desc->uri,
            .start_ms = desc->start_ms,
            .loop = desc->loop,
            .timeout_ms = desc->timeout_ms,
            .headers = desc->headers,
            .header_count = desc->header_count,
        };
        return audio_source_http_create(&src, out);
    }
    return audio_source_file_create(desc->uri, out);
}

static void emit_status(struct audio_playback_t *svc)
{
    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    audio_playback_status_t snap = svc->status;
    xSemaphoreGive(svc->state_lock);
    if (svc->config.event) {
        svc->config.event(&snap, svc->config.user_ctx);
    }
}

static void set_state_and_emit(struct audio_playback_t *svc, audio_playback_state_t state,
                               esp_err_t err, audio_playback_error_t kind, int http_status)
{
    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    svc->status.state = state;
    svc->status.last_error = err;
    svc->status.error_kind = kind;
    svc->status.http_status = http_status;
    if (state != AUDIO_PLAYER_PREPARING && state != AUDIO_PLAYER_PLAYING) {
        svc->status.buffering = false;
    }
    xSemaphoreGive(svc->state_lock);
    emit_status(svc);
}

static void source_buffering_cb(void *ctx, bool buffering)
{
    struct audio_playback_t *svc = ctx;
    bool notify = false;
    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    if ((svc->status.state == AUDIO_PLAYER_PREPARING || svc->status.state == AUDIO_PLAYER_PLAYING) &&
            svc->status.buffering != buffering) {
        svc->status.buffering = buffering;
        notify = true;
    }
    xSemaphoreGive(svc->state_lock);
    if (notify) {
        emit_status(svc);
    }
}

static void close_current_pipeline(struct audio_playback_t *svc)
{
    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    audio_source_t *src = svc->active_source;
    svc->active_source = NULL;
    xSemaphoreGive(svc->state_lock);

    audio_pipeline_close(svc->pipeline);
    if (src) {
        src->ops->destroy(src);
    }
}

static void pipe_info_cb(const audio_playback_format_t *fmt, uint32_t bitrate,
                         int64_t duration_ms, void *ctx)
{
    struct audio_playback_t *svc = ctx;
    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    if (fmt) {
        svc->status.source_format = *fmt;
    }
    svc->status.bitrate = bitrate;
    if (duration_ms > 0) {
        svc->status.duration_ms = duration_ms;
    }
    xSemaphoreGive(svc->state_lock);
}

static esp_err_t pipe_pcm_cb(const void *pcm, size_t bytes, void *ctx)
{
    struct audio_playback_t *svc = ctx;
    size_t offset = 0;
    while (offset < bytes) {
        if (atomic_load(&svc->abort_req) || atomic_load(&svc->has_cmd)) {
            return ESP_ERR_INVALID_STATE;
        }
        size_t written = 0;
        esp_err_t err = svc->config.write((const uint8_t *)pcm + offset, bytes - offset, &written, svc->config.user_ctx);
        if (err == ESP_ERR_TIMEOUT || (err == ESP_OK && written == 0)) {
            vTaskDelay(pdMS_TO_TICKS(AUDIO_PLAYBACK_WRITE_MS));
            continue;
        }
        if (err != ESP_OK) {
            return err;
        }
        offset += written;
    }
    return ESP_OK;
}

static esp_err_t open_pipeline_at(struct audio_playback_t *svc, int64_t start_ms)
{
    close_current_pipeline(svc);

    audio_source_t *src = NULL;
    esp_err_t err = create_source_from_saved(&svc->current_desc, &src);
    if (err != ESP_OK) {
        return err;
    }
    src->on_buffering = source_buffering_cb;
    src->buffering_ctx = svc;

    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    svc->active_source = src;
    xSemaphoreGive(svc->state_lock);

    audio_playback_format_t src_fmt = {0};
    uint32_t bitrate = 0;
    int64_t duration_ms = 0;
    audio_playback_error_t kind = AUDIO_PLAYBACK_ERR_NONE;
    err = audio_pipeline_open(svc->pipeline, src, start_ms, &src_fmt, &bitrate, &duration_ms, &kind);
    if (err != ESP_OK) {
        int http_status = src->http_status;
        if (kind == AUDIO_PLAYBACK_ERR_NONE) {
            kind = src->error_kind != AUDIO_PLAYBACK_ERR_NONE ? src->error_kind : AUDIO_PLAYBACK_ERR_IO;
        }
        close_current_pipeline(svc);
        if (atomic_load(&svc->abort_req)) {
            return ESP_ERR_INVALID_STATE;
        }
        set_state_and_emit(svc, AUDIO_PLAYER_ERROR, err, kind, http_status);
        return err;
    }

    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    svc->status.source_format = src_fmt;
    svc->status.bitrate = bitrate;
    svc->status.duration_ms = duration_ms;
    svc->status.position_ms = start_ms;
    xSemaphoreGive(svc->state_lock);
    return ESP_OK;
}

static void handle_seek_cmd(struct audio_playback_t *svc, actor_cmd_t *cmd)
{
    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    audio_playback_state_t prev = svc->status.state;
    bool has_src = svc->current_desc.uri != NULL;
    xSemaphoreGive(svc->state_lock);

    if (!has_src || prev == AUDIO_PLAYER_IDLE || prev == AUDIO_PLAYER_STOPPED) {
        cmd->result = ESP_ERR_INVALID_STATE;
        return;
    }

    if (svc->config.reset_sink) {
        svc->config.reset_sink(svc->config.user_ctx);
    }

    atomic_store(&svc->abort_req, false);
    esp_err_t err = audio_pipeline_seek(svc->pipeline, cmd->position_ms);
    if (err != ESP_OK) {
        err = open_pipeline_at(svc, cmd->position_ms);
    }
    if (err != ESP_OK) {
        cmd->result = err;
        return;
    }

    audio_playback_state_t next = (prev == AUDIO_PLAYER_PAUSED) ? AUDIO_PLAYER_PAUSED : AUDIO_PLAYER_PLAYING;
    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    svc->status.position_ms = cmd->position_ms;
    svc->status.buffering = false;
    xSemaphoreGive(svc->state_lock);
    set_state_and_emit(svc, next, ESP_OK, AUDIO_PLAYBACK_ERR_NONE, 0);
    cmd->result = ESP_OK;
}

static void process_pending_cmd(struct audio_playback_t *svc, bool *should_exit)
{
    if (!atomic_load(&svc->has_cmd)) {
        return;
    }
    actor_cmd_t cmd = svc->pending_cmd;
    memset(&svc->pending_cmd, 0, sizeof(svc->pending_cmd));
    atomic_store(&svc->has_cmd, false);

    switch (cmd.type) {
    case CMD_PLAY:
        close_current_pipeline(svc);
        free_saved_source(&svc->current_desc);
        svc->current_desc = cmd.source;
        atomic_store(&svc->abort_req, false);
        if (svc->config.reset_sink) {
            svc->config.reset_sink(svc->config.user_ctx);
        }
        xSemaphoreTake(svc->state_lock, portMAX_DELAY);
        svc->status = (audio_playback_status_t) {
            .state = AUDIO_PLAYER_PREPARING,
            .position_ms = svc->current_desc.start_ms,
            .loop = svc->current_desc.loop,
            .buffering = audio_url_is_http(svc->current_desc.uri),
        };
        xSemaphoreGive(svc->state_lock);
        emit_status(svc);
        /* Return control to caller immediately while the actor opens the source. */
        cmd.result = ESP_OK;
        svc->pending_cmd.result = cmd.result;
        xSemaphoreGive(svc->cmd_done);
        if (open_pipeline_at(svc, svc->current_desc.start_ms) == ESP_OK &&
                !atomic_load(&svc->abort_req) && !atomic_load(&svc->has_cmd)) {
            set_state_and_emit(svc, AUDIO_PLAYER_PLAYING, ESP_OK, AUDIO_PLAYBACK_ERR_NONE, 0);
        }
        return;

    case CMD_STOP:
        close_current_pipeline(svc);
        free_saved_source(&svc->current_desc);
        atomic_store(&svc->abort_req, false);
        if (svc->config.reset_sink) {
            svc->config.reset_sink(svc->config.user_ctx);
        }
        xSemaphoreTake(svc->state_lock, portMAX_DELAY);
        svc->status.loop = false;
        xSemaphoreGive(svc->state_lock);
        set_state_and_emit(svc, AUDIO_PLAYER_STOPPED, ESP_OK, AUDIO_PLAYBACK_ERR_NONE, 0);
        cmd.result = ESP_OK;
        break;

    case CMD_PAUSE: {
        xSemaphoreTake(svc->state_lock, portMAX_DELAY);
        audio_playback_state_t st = svc->status.state;
        xSemaphoreGive(svc->state_lock);
        if (st == AUDIO_PLAYER_PLAYING) {
            set_state_and_emit(svc, AUDIO_PLAYER_PAUSED, ESP_OK, AUDIO_PLAYBACK_ERR_NONE, 0);
            cmd.result = ESP_OK;
        } else {
            cmd.result = ESP_ERR_INVALID_STATE;
        }
        break;
    }

    case CMD_RESUME: {
        xSemaphoreTake(svc->state_lock, portMAX_DELAY);
        audio_playback_state_t st = svc->status.state;
        xSemaphoreGive(svc->state_lock);
        if (st == AUDIO_PLAYER_PAUSED) {
            set_state_and_emit(svc, AUDIO_PLAYER_PLAYING, ESP_OK, AUDIO_PLAYBACK_ERR_NONE, 0);
            cmd.result = ESP_OK;
        } else {
            cmd.result = ESP_ERR_INVALID_STATE;
        }
        break;
    }

    case CMD_SEEK:
        handle_seek_cmd(svc, &cmd);
        break;

    case CMD_DELETE:
        close_current_pipeline(svc);
        free_saved_source(&svc->current_desc);
        *should_exit = true;
        cmd.result = ESP_OK;
        break;

    default:
        break;
    }

    svc->pending_cmd.result = cmd.result;
    xSemaphoreGive(svc->cmd_done);
}

static void handle_end_of_stream(struct audio_playback_t *svc)
{
    if (svc->config.drain) {
        set_state_and_emit(svc, AUDIO_PLAYER_DRAINING, ESP_OK, AUDIO_PLAYBACK_ERR_NONE, 0);
        while (!atomic_load(&svc->abort_req) && !atomic_load(&svc->has_cmd)) {
            esp_err_t derr = svc->config.drain(svc->config.user_ctx);
            if (derr == ESP_OK) {
                break;
            }
            if (derr == ESP_ERR_TIMEOUT) {
                vTaskDelay(pdMS_TO_TICKS(AUDIO_PLAYBACK_DRAIN_MS));
                continue;
            }
            close_current_pipeline(svc);
            set_state_and_emit(svc, AUDIO_PLAYER_ERROR, derr, AUDIO_PLAYBACK_ERR_IO, 0);
            return;
        }
        if (atomic_load(&svc->abort_req) || atomic_load(&svc->has_cmd)) {
            return;
        }
    }

    if (svc->current_desc.loop) {
        if (svc->config.reset_sink) {
            svc->config.reset_sink(svc->config.user_ctx);
        }
        xSemaphoreTake(svc->state_lock, portMAX_DELAY);
        svc->status.position_ms = 0;
        svc->status.state = AUDIO_PLAYER_PREPARING;
        xSemaphoreGive(svc->state_lock);
        emit_status(svc);

        esp_err_t err = audio_pipeline_seek(svc->pipeline, 0);
        if (err != ESP_OK) {
            err = open_pipeline_at(svc, 0);
        }
        if (err == ESP_OK && !atomic_load(&svc->abort_req) && !atomic_load(&svc->has_cmd)) {
            set_state_and_emit(svc, AUDIO_PLAYER_PLAYING, ESP_OK, AUDIO_PLAYBACK_ERR_NONE, 0);
        }
        return;
    }

    close_current_pipeline(svc);
    set_state_and_emit(svc, AUDIO_PLAYER_FINISHED, ESP_OK, AUDIO_PLAYBACK_ERR_NONE, 0);
}

static void playback_actor_task(void *arg)
{
    struct audio_playback_t *svc = arg;
    bool should_exit = false;

    while (!should_exit) {
        process_pending_cmd(svc, &should_exit);
        if (should_exit) {
            break;
        }

        xSemaphoreTake(svc->state_lock, portMAX_DELAY);
        audio_playback_state_t st = svc->status.state;
        xSemaphoreGive(svc->state_lock);

        if (st != AUDIO_PLAYER_PLAYING) {
            xSemaphoreTake(svc->cmd_notify, portMAX_DELAY);
            continue;
        }

        bool eos = false;
        int64_t pos_ms = 0;
        audio_playback_error_t err_kind = AUDIO_PLAYBACK_ERR_NONE;
        esp_err_t err = audio_pipeline_step(svc->pipeline, pipe_pcm_cb, pipe_info_cb, svc,
                                            &eos, &pos_ms, &err_kind);
        if (atomic_load(&svc->abort_req) || atomic_load(&svc->has_cmd)) {
            continue;
        }
        if (err != ESP_OK) {
            int http_status = svc->active_source ? svc->active_source->http_status : 0;
            close_current_pipeline(svc);
            set_state_and_emit(svc, AUDIO_PLAYER_ERROR, err,
                               err_kind != AUDIO_PLAYBACK_ERR_NONE ? err_kind : AUDIO_PLAYBACK_ERR_IO,
                               http_status);
            continue;
        }

        xSemaphoreTake(svc->state_lock, portMAX_DELAY);
        svc->status.position_ms = pos_ms;
        xSemaphoreGive(svc->state_lock);

        if (eos) {
            handle_end_of_stream(svc);
        }
    }

    close_current_pipeline(svc);
    free_saved_source(&svc->current_desc);
    xSemaphoreGive(svc->actor_done);
    vTaskDelete(NULL);
}

static esp_err_t send_actor_cmd(struct audio_playback_t *svc, actor_cmd_type_t type,
                                const saved_source_t *source, int64_t position_ms,
                                bool set_abort_req, bool abort_source)
{
    if (!svc) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(svc->cmd_lock, portMAX_DELAY);
    if (set_abort_req) {
        atomic_store(&svc->abort_req, true);
    }
    if (abort_source) {
        xSemaphoreTake(svc->state_lock, portMAX_DELAY);
        audio_source_t *src = svc->active_source;
        if (src) {
            src->ops->abort(src);
        }
        xSemaphoreGive(svc->state_lock);
    }

    (void)xSemaphoreTake(svc->cmd_done, 0);
    svc->pending_cmd = (actor_cmd_t) {
        .type = type,
        .position_ms = position_ms,
        .result = ESP_OK,
    };
    if (source) {
        svc->pending_cmd.source = *source;
    }
    atomic_store(&svc->has_cmd, true);
    xSemaphoreGive(svc->cmd_notify);
    xSemaphoreTake(svc->cmd_done, portMAX_DELAY);
    esp_err_t ret = svc->pending_cmd.result;
    xSemaphoreGive(svc->cmd_lock);
    return ret;
}

esp_err_t audio_playback_create(const audio_playback_config_t *config, audio_playback_handle_t *ret_player)
{
    if (!config || !ret_player || !config->write ||
            config->output_format.sample_rate < 8000 ||
            config->output_format.channels < 1 || config->output_format.channels > 2 ||
            (config->output_format.bits != 16 && config->output_format.bits != 32)) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_player = NULL;

    if (audio_playback_init() != ESP_OK) {
        return ESP_FAIL;
    }

    struct audio_playback_t *svc = calloc(1, sizeof(*svc));
    if (!svc) {
        return ESP_ERR_NO_MEM;
    }
    svc->config = *config;
    svc->state_lock = xSemaphoreCreateMutex();
    svc->cmd_lock = xSemaphoreCreateMutex();
    svc->cmd_notify = xSemaphoreCreateBinary();
    svc->cmd_done = xSemaphoreCreateBinary();
    svc->actor_done = xSemaphoreCreateBinary();
    esp_err_t err = (svc->state_lock && svc->cmd_lock && svc->cmd_notify &&
                     svc->cmd_done && svc->actor_done) ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = audio_pipeline_create(&config->output_format, &svc->pipeline);
    }
    if (err == ESP_OK) {
        if (xTaskCreate(playback_actor_task, "audio_playback", AUDIO_PLAYBACK_ACTOR_STACK,
                        svc, AUDIO_PLAYBACK_ACTOR_PRIO, NULL) != pdPASS) {
            err = ESP_ERR_NO_MEM;
        } else {
            svc->actor_started = true;
        }
    }
    if (err != ESP_OK) {
        audio_playback_delete(svc);
        return err;
    }
    *ret_player = svc;
    return ESP_OK;
}

void audio_playback_delete(audio_playback_handle_t svc)
{
    if (!svc) {
        return;
    }
    if (svc->actor_started) {
        (void)send_actor_cmd(svc, CMD_DELETE, NULL, 0, true, true);
        xSemaphoreTake(svc->actor_done, portMAX_DELAY);
        svc->actor_started = false;
    }
    audio_pipeline_destroy(svc->pipeline);
    svc->pipeline = NULL;
    free_saved_source(&svc->current_desc);
    if (svc->actor_done) {
        vSemaphoreDelete(svc->actor_done);
        svc->actor_done = NULL;
    }
    if (svc->cmd_done) {
        vSemaphoreDelete(svc->cmd_done);
        svc->cmd_done = NULL;
    }
    if (svc->cmd_notify) {
        vSemaphoreDelete(svc->cmd_notify);
        svc->cmd_notify = NULL;
    }
    if (svc->cmd_lock) {
        vSemaphoreDelete(svc->cmd_lock);
        svc->cmd_lock = NULL;
    }
    if (svc->state_lock) {
        vSemaphoreDelete(svc->state_lock);
        svc->state_lock = NULL;
    }
    free(svc);
}

esp_err_t audio_playback_play(audio_playback_handle_t svc, const audio_playback_source_t *source)
{
    saved_source_t copy;
    esp_err_t err = copy_saved_source(&copy, source);
    if (err != ESP_OK) {
        return err;
    }
    err = send_actor_cmd(svc, CMD_PLAY, &copy, 0, true, true);
    if (err != ESP_OK) {
        free_saved_source(&copy);
    }
    return err;
}

esp_err_t audio_playback_stop(audio_playback_handle_t svc)
{
    return send_actor_cmd(svc, CMD_STOP, NULL, 0, true, true);
}

esp_err_t audio_playback_pause(audio_playback_handle_t svc)
{
    return send_actor_cmd(svc, CMD_PAUSE, NULL, 0, false, false);
}

esp_err_t audio_playback_resume(audio_playback_handle_t svc)
{
    return send_actor_cmd(svc, CMD_RESUME, NULL, 0, false, false);
}

esp_err_t audio_playback_seek(audio_playback_handle_t svc, int64_t position_ms)
{
    if (!svc || position_ms < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    bool preparing = svc->status.state == AUDIO_PLAYER_PREPARING;
    xSemaphoreGive(svc->state_lock);
    /* Keep active_source intact for in-place seek unless still opening in PREPARING. */
    return send_actor_cmd(svc, CMD_SEEK, NULL, position_ms, true, preparing);
}

esp_err_t audio_playback_get_status(audio_playback_handle_t svc, audio_playback_status_t *out_status)
{
    if (!svc || !out_status) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(svc->state_lock, portMAX_DELAY);
    *out_status = svc->status;
    xSemaphoreGive(svc->state_lock);
    return ESP_OK;
}

const char *audio_playback_state_name(audio_playback_state_t state)
{
    static const char *const names[] = {
        [AUDIO_PLAYER_IDLE] = "idle",
        [AUDIO_PLAYER_PREPARING] = "preparing",
        [AUDIO_PLAYER_PLAYING] = "playing",
        [AUDIO_PLAYER_PAUSED] = "paused",
        [AUDIO_PLAYER_DRAINING] = "draining",
        [AUDIO_PLAYER_STOPPED] = "stopped",
        [AUDIO_PLAYER_FINISHED] = "finished",
        [AUDIO_PLAYER_ERROR] = "error",
    };
    return (unsigned)state < sizeof(names) / sizeof(names[0]) ? names[state] : "unknown";
}

const char *audio_playback_error_name(audio_playback_error_t error_kind)
{
    static const char *const names[] = {
        [AUDIO_PLAYBACK_ERR_NONE] = NULL,
        [AUDIO_PLAYBACK_ERR_TIMEOUT] = "timeout",
        [AUDIO_PLAYBACK_ERR_DNS] = "dns_error",
        [AUDIO_PLAYBACK_ERR_CONNECT] = "connect_failed",
        [AUDIO_PLAYBACK_ERR_TLS] = "tls_error",
        [AUDIO_PLAYBACK_ERR_HTTP_STATUS] = "http_error",
        [AUDIO_PLAYBACK_ERR_UNSUPPORTED] = "unsupported",
        [AUDIO_PLAYBACK_ERR_NETWORK] = "network_error",
        [AUDIO_PLAYBACK_ERR_CANCELLED] = "cancelled",
        [AUDIO_PLAYBACK_ERR_IO] = "io_error",
    };
    return (unsigned)error_kind < sizeof(names) / sizeof(names[0]) ? names[error_kind] : "io_error";
}
