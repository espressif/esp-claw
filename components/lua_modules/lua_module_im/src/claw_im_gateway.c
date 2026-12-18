/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native channel dispatch with explicit ownership, bounded admission and callback leases.
#include "claw_im_gateway.h"
#include <stdatomic.h>
#include <stdio.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "claw_task.h"
#include "esp_timer.h"
#include "freertos/semphr.h"

#define MAX_PLATFORMS 32
#define DRAIN_POLL_MS 10
#define MAX_SEND_WORKERS 16
#define NETWORK_POLL_MS 200

esp_err_t claw_im_gateway_check_control(const claw_im_gateway_control_t *control)
{
    if (!control) {
        return ESP_OK;
    }
    if (control->deadline_us && esp_timer_get_time() >= control->deadline_us) {
        return ESP_ERR_TIMEOUT;
    }
    return control->stop_requested && control->stop_requested(control->ctx) ? CLAW_IM_ERR_CANCELLED : ESP_OK;
}

uint32_t claw_im_gateway_remaining_ms(const claw_im_gateway_control_t *control, uint32_t maximum_ms)
{
    if (claw_im_gateway_check_control(control) != ESP_OK) {
        return 0;
    }
    if (!control || !control->deadline_us) {
        return maximum_ms;
    }
    int64_t remaining = (control->deadline_us - esp_timer_get_time()) / 1000;
    if (remaining <= 0) {
        return 0;
    }
    return remaining < maximum_ms ? (uint32_t)remaining : maximum_ms;
}

typedef struct {
    bool used, enabled, sending;
    size_t leases, asynchronous;
    char channel[CLAW_IM_CHANNEL_BYTES];
    claw_im_gateway_platform_ops_t ops;
    void *user_ctx;
} platform_t;
typedef struct send_request_t send_request_t;
struct send_request_t {
    send_request_t *next;
    claw_im_gateway_handle_t owner;
    platform_t *platform;
    claw_im_gateway_message_t message;
    claw_im_gateway_control_t source_control, control;
    claw_im_gateway_send_complete_fn complete;
    void *ctx;
    size_t bytes;
    char strings[];
};
static void send_worker(void *arg);
struct claw_im_gateway_t {
    SemaphoreHandle_t mutex, send_wake;
    send_request_t *send_head, *send_tail;
    size_t send_requests, send_bytes, max_send_requests, max_send_bytes;
    uint32_t send_stack_bytes;
    atomic_uint workers_running;
    size_t max_send_workers;
    platform_t *platforms;
    size_t capacity;
    bool stopping;
    claw_im_gateway_inbound_handler_fn inbound;
    void *inbound_ctx;
    bool (*network_ready)(void *ctx);
    void *network_ready_ctx;
};
typedef struct callback_frame_t {
    claw_im_gateway_handle_t gateway;
    struct callback_frame_t *previous;
} callback_frame_t;
static _Thread_local callback_frame_t *callback_frame;
static bool inside_callback(claw_im_gateway_handle_t h)
{
    for (callback_frame_t *frame = callback_frame; frame; frame = frame->previous) {
        if (frame->gateway == h) {
            return true;
        }
    }
    return false;
}

static void lock(claw_im_gateway_handle_t h)
{
    xSemaphoreTake(h->mutex, portMAX_DELAY);
}

static void unlock(claw_im_gateway_handle_t h)
{
    xSemaphoreGive(h->mutex);
}

static bool required(const char *text, size_t size)
{
    return text && text[0] && strnlen(text, size) < size;
}

static bool optional(const char *text, size_t size)
{
    return !text || strnlen(text, size) < size;
}

static platform_t *find(claw_im_gateway_handle_t h, const char *channel)
{
    for (size_t i = 0; i < h->capacity; ++i) {
        if (h->platforms[i].used && !strcmp(h->platforms[i].channel, channel)) {
            return &h->platforms[i];
        }
    }
    return NULL;
}

esp_err_t claw_im_gateway_create(const claw_im_gateway_config_t *config, claw_im_gateway_handle_t *out)
{
    if (!config || !out || !config->max_platforms || config->max_platforms > MAX_PLATFORMS || !config->max_send_workers ||
            config->max_send_workers > MAX_SEND_WORKERS || !config->max_send_requests || config->max_send_requests > 128 ||
            !config->max_send_bytes || config->max_send_bytes > 16 * 1024 * 1024 || config->send_stack_bytes < 8192 ||
            config->send_stack_bytes > 65536) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_im_gateway_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->capacity = config->max_platforms;
    h->platforms = calloc(h->capacity, sizeof(*h->platforms));
    h->mutex = xSemaphoreCreateMutex();
    h->send_wake = xSemaphoreCreateCounting(MAX_SEND_WORKERS, 0);
    h->max_send_requests = config->max_send_requests;
    h->max_send_bytes = config->max_send_bytes;
    h->send_stack_bytes = config->send_stack_bytes;
    atomic_init(&h->workers_running, 0);
    h->max_send_workers = config->max_send_workers;
    if (h->max_send_workers > h->capacity) {
        h->max_send_workers = h->capacity;
    }
    if (!h->platforms || !h->mutex || !h->send_wake) {
        if (h->send_wake) {
            vSemaphoreDelete(h->send_wake);
        }
        if (h->mutex) {
            vSemaphoreDelete(h->mutex);
        }
        free(h->platforms);
        free(h);
        return ESP_ERR_NO_MEM;
    }
    h->inbound = config->inbound_handler;
    h->inbound_ctx = config->inbound_user_ctx;
    h->network_ready = config->network_ready;
    h->network_ready_ctx = config->network_ready_ctx;
    *out = h;
    return ESP_OK;
}

esp_err_t claw_im_gateway_register_platform(claw_im_gateway_handle_t h, const claw_im_gateway_platform_config_t *config)
{
    if (!h || !config || !required(config->channel, CLAW_IM_CHANNEL_BYTES) || !config->ops ||
            !config->ops->send_message) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    if (h->stopping) {
        unlock(h);
        return ESP_ERR_INVALID_STATE;
    }
    platform_t *p = find(h, config->channel);
    if (p) {
        bool same = p->user_ctx == config->user_ctx && p->ops.is_ready == config->ops->is_ready &&
                    p->ops.send_message == config->ops->send_message && p->ops.send_image == config->ops->send_image &&
                    p->ops.send_file == config->ops->send_file;
        unlock(h);
        return same ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    for (size_t i = 0; i < h->capacity; ++i) {
        if (!h->platforms[i].used) {
            p = &h->platforms[i];
            break;
        }
    }
    if (!p) {
        unlock(h);
        return ESP_ERR_NO_MEM;
    }
    p->used = true;
    strcpy(p->channel, config->channel);
    p->ops = *config->ops;
    p->user_ctx = config->user_ctx;
    unlock(h);
    return ESP_OK;
}

esp_err_t claw_im_gateway_unregister_platform(claw_im_gateway_handle_t h, const char *channel)
{
    if (!h || !required(channel, CLAW_IM_CHANNEL_BYTES)) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    platform_t *p = find(h, channel);
    esp_err_t err = !p ? ESP_ERR_NOT_FOUND : p->leases ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        memset(p, 0, sizeof(*p));
    }
    unlock(h);
    return err;
}

esp_err_t claw_im_gateway_set_platform_enabled(claw_im_gateway_handle_t h, const char *channel, bool enabled)
{
    if (!h || !required(channel, CLAW_IM_CHANNEL_BYTES)) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    platform_t *p = find(h, channel);
    esp_err_t err = !p ? ESP_ERR_NOT_FOUND : enabled && h->stopping ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        p->enabled = enabled;
    }
    xSemaphoreGive(h->send_wake);
    unlock(h);
    return err;
}

static esp_err_t wait_idle(claw_im_gateway_handle_t h, const char *channel, uint32_t timeout_ms)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        size_t active = 0;
        lock(h);
        for (size_t i = 0; i < h->capacity; ++i) {
            if (h->platforms[i].used && (!channel || !strcmp(channel, h->platforms[i].channel))) {
                active += h->platforms[i].leases;
            }
        }
        unlock(h);
        if (!active && (channel || !atomic_load(&h->workers_running))) {
            return ESP_OK;
        }
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(DRAIN_POLL_MS));
    }
}

esp_err_t claw_im_gateway_drain_platform(claw_im_gateway_handle_t h, const char *channel, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (inside_callback(h)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = claw_im_gateway_set_platform_enabled(h, channel, false);
    return err == ESP_OK ? wait_idle(h, channel, timeout_ms) : err;
}

esp_err_t claw_im_gateway_stop(claw_im_gateway_handle_t h, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (inside_callback(h)) {
        return ESP_ERR_INVALID_STATE;
    }
    lock(h);
    h->stopping = true;
    xSemaphoreGive(h->send_wake);
    unlock(h);
    return wait_idle(h, NULL, timeout_ms);
}

esp_err_t claw_im_gateway_delete(claw_im_gateway_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    lock(h);
    bool busy = !h->stopping || atomic_load(&h->workers_running) || h->send_requests;
    for (size_t i = 0; i < h->capacity; ++i) {
        busy |= h->platforms[i].used;
    }
    unlock(h);
    if (busy) {
        return ESP_ERR_INVALID_STATE;
    }
    vSemaphoreDelete(h->send_wake);
    vSemaphoreDelete(h->mutex);
    free(h->platforms);
    free(h);
    return ESP_OK;
}

static esp_err_t acquire(claw_im_gateway_handle_t h, const char *channel, bool sending, size_t bytes, platform_t **out)
{
    if (!h || !required(channel, CLAW_IM_CHANNEL_BYTES)) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    platform_t *p = find(h, channel);
    esp_err_t err = h->stopping                              ? ESP_ERR_INVALID_STATE
                    : !p                                     ? ESP_ERR_NOT_FOUND
                    : !p->enabled || (sending && (p->sending || p->asynchronous)) ? ESP_ERR_INVALID_STATE
                    : ESP_OK;
    if (err == ESP_OK && sending &&
            (h->send_requests >= h->max_send_requests || bytes > h->max_send_bytes - h->send_bytes)) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        if (sending) {
            ++h->send_requests;
            h->send_bytes += bytes;
        }
        ++p->leases;
        if (sending) {
            p->sending = true;
        }
        *out = p;
    }
    unlock(h);
    return err;
}

static void release(claw_im_gateway_handle_t h, platform_t *p, bool sending, size_t bytes)
{
    lock(h);
    --p->leases;
    if (sending) {
        p->sending = false;
        --h->send_requests;
        h->send_bytes -= bytes;
        xSemaphoreGive(h->send_wake);
    }
    unlock(h);
}

bool claw_im_gateway_channel_is_available(claw_im_gateway_handle_t h, const char *channel)
{
    platform_t *p;
    if (acquire(h, channel, false, 0, &p) != ESP_OK) {
        return false;
    }
    callback_frame_t frame = {.gateway = h, .previous = callback_frame};
    callback_frame = &frame;
    bool ready = !p->ops.is_ready || p->ops.is_ready(p->user_ctx);
    callback_frame = frame.previous;
    release(h, p, false, 0);
    return ready;
}

bool claw_im_gateway_wait_network(claw_im_gateway_handle_t h, const atomic_bool *stop)
{
    while (!atomic_load(stop) && h->network_ready && !h->network_ready(h->network_ready_ctx)) {
        vTaskDelay(pdMS_TO_TICKS(NETWORK_POLL_MS));
    }
    return !atomic_load(stop);
}

void claw_im_approval_button(const claw_im_gateway_message_t *message, bool allow, char out[CLAW_IM_APPROVAL_BYTES])
{
    snprintf(out, CLAW_IM_APPROVAL_BYTES, "claw:%c:%08" PRIx32 "%08" PRIx32, allow ? 'y' : 'n',
             message->session_id, message->approval_request);
}

static bool message_valid(const claw_im_gateway_message_t *message)
{
    return message && required(message->channel, CLAW_IM_CHANNEL_BYTES) &&
           required(message->chat_id, CLAW_IM_CHAT_BYTES) && required(message->message, CLAW_IM_TEXT_BYTES + 1) &&
           optional(message->message_id, CLAW_IM_CHAT_BYTES) && optional(message->event_type, CLAW_IM_EVENT_BYTES) &&
           optional(message->link_url, CLAW_IM_LINK_URL_BYTES) && optional(message->link_label, CLAW_IM_LINK_LABEL_BYTES);
}

static size_t message_bytes(const claw_im_gateway_message_t *message)
{
    const char *fields[] = {message->channel, message->chat_id, message->message, message->message_id,
                            message->event_type, message->link_url, message->link_label
                           };
    size_t bytes = sizeof(send_request_t);
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        if (fields[i]) {
            bytes += strlen(fields[i]) + 1;
        }
    }
    return bytes;
}

static bool async_stopped(void *ctx)
{
    send_request_t *request = ctx;
    lock(request->owner);
    bool stopped = request->owner->stopping || !request->platform->enabled;
    unlock(request->owner);
    return stopped || (request->source_control.stop_requested &&
                       request->source_control.stop_requested(request->source_control.ctx));
}

static void release_async(claw_im_gateway_handle_t h, platform_t *p, size_t bytes)
{
    lock(h);
    --p->leases;
    --p->asynchronous;
    --h->send_requests;
    h->send_bytes -= bytes;
    xSemaphoreGive(h->send_wake);
    unlock(h);
}

static void send_worker(void *arg)
{
    claw_im_gateway_handle_t h = arg;
    for (;;) {
        lock(h);
        send_request_t **link = &h->send_head, *previous = NULL;
        while (*link) {
            platform_t *candidate = (*link)->platform;
            // Skip a busy platform; callbacks as well as backend calls keep
            // FIFO order within a platform, including during terminal stop.
            if (!candidate->sending) {
                break;
            }
            previous = *link;
            link = &(*link)->next;
        }
        send_request_t *request = *link;
        if (!request && h->stopping) {
            atomic_fetch_sub(&h->workers_running, 1);
            unlock(h);
            claw_task_delete(NULL);
            return;
        }
        if (!request) {
            unlock(h);
            xSemaphoreTake(h->send_wake, pdMS_TO_TICKS(DRAIN_POLL_MS));
            continue;
        }
        *link = request->next;
        if (h->send_tail == request) {
            h->send_tail = previous;
        }
        platform_t *p = request->platform;
        bool claimed = !h->stopping && p->enabled && !p->sending;
        if (claimed) {
            p->sending = true;
        }
        unlock(h);
        callback_frame_t frame = {.gateway = h, .previous = callback_frame};
        callback_frame = &frame;
        esp_err_t err = claimed ? claw_im_gateway_check_control(&request->control) : CLAW_IM_ERR_CANCELLED;
        if (err == ESP_OK && p->ops.is_ready && !p->ops.is_ready(p->user_ctx)) {
            err = ESP_ERR_INVALID_STATE;
        }
        if (err == ESP_OK) {
            err = claw_im_gateway_check_control(&request->control);
        }
        if (err == ESP_OK) {
            err = p->ops.send_message(&request->message, p->user_ctx);
        }
        request->complete(err, request->ctx);
        callback_frame = frame.previous;
        // Callback ownership ends before admission/leases are returned. Stop
        // cannot report success while a completion is still using the owner.
        lock(h);
        if (claimed) {
            p->sending = false;
        }
        unlock(h);
        size_t bytes = request->bytes;
        free(request);
        release_async(h, p, bytes);
    }
}

static esp_err_t send_async(claw_im_gateway_handle_t h,
                            const claw_im_gateway_message_t *message,
                            claw_im_gateway_send_complete_fn complete, void *ctx, bool try_only)
{
    if (!h || !complete || !message_valid(message)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = claw_im_gateway_check_control(message->control);
    if (err != ESP_OK) {
        return err;
    }
    size_t bytes = message_bytes(message);
    lock(h);
    platform_t *p = find(h, message->channel);
    err = h->stopping ? ESP_ERR_INVALID_STATE : !p ? ESP_ERR_NOT_FOUND
          : !p->enabled ? ESP_ERR_INVALID_STATE
          : try_only && (p->sending || p->asynchronous) ? ESP_ERR_NOT_FINISHED
          : h->send_requests >= h->max_send_requests || bytes > h->max_send_bytes - h->send_bytes ? ESP_ERR_NO_MEM
          : ESP_OK;
    if (err == ESP_OK) {
        ++h->send_requests;
        h->send_bytes += bytes;
        ++p->leases;
        ++p->asynchronous;
    }
    unlock(h);
    if (err != ESP_OK) {
        return err;
    }
    send_request_t *request = calloc(1, bytes);
    if (!request) {
        release_async(h, p, bytes);
        return ESP_ERR_NO_MEM;
    }
    request->owner = h;
    request->platform = p;
    request->bytes = bytes;
    request->complete = complete;
    request->ctx = ctx;
    if (message->control) {
        request->source_control = *message->control;
    }
    request->control = (claw_im_gateway_control_t) {
        .stop_requested = async_stopped,
        .ctx = request,
        .deadline_us = request->source_control.deadline_us
    };
    request->message.session_id = message->session_id;
    request->message.agent_output = message->agent_output;
    request->message.approval_request = message->approval_request;
    request->message.control = &request->control;
    char *cursor = request->strings;
#define COPY(field) do { \
    if (message->field) { \
        size_t length = strlen(message->field) + 1; \
        memcpy(cursor, message->field, length); \
        request->message.field = cursor; \
        cursor += length; \
    } \
} while (0)
    COPY(channel); COPY(chat_id); COPY(message); COPY(message_id);
    COPY(event_type); COPY(link_url); COPY(link_label);
#undef COPY
    lock(h);
    if (h->stopping || !p->enabled) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        const claw_task_config_t task = {.name = "im_send", .stack_size = h->send_stack_bytes, .priority = 3,
                                         .core_id = tskNO_AFFINITY, .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                                        };
        while (atomic_load(&h->workers_running) < h->max_send_workers) {
            atomic_fetch_add(&h->workers_running, 1);
            if (claw_task_create(&task, send_worker, h, NULL) != pdPASS) {
                atomic_fetch_sub(&h->workers_running, 1);
                if (!atomic_load(&h->workers_running)) {
                    err = ESP_ERR_NO_MEM;
                }
                break;
            }
        }
    }
    if (err == ESP_OK) {
        if (h->send_tail) {
            h->send_tail->next = request;
        } else {
            h->send_head = request;
        }
        h->send_tail = request;
        xSemaphoreGive(h->send_wake);
    }
    unlock(h);
    if (err != ESP_OK) {
        free(request);
        release_async(h, p, bytes);
    }
    return err;
}

esp_err_t claw_im_gateway_send_message_async(claw_im_gateway_handle_t h, const claw_im_gateway_message_t *message,
                                             claw_im_gateway_send_complete_fn complete, void *ctx)
{
    return send_async(h, message, complete, ctx, false);
}

esp_err_t claw_im_gateway_try_send_message_async(claw_im_gateway_handle_t h, const claw_im_gateway_message_t *message,
                                                 claw_im_gateway_send_complete_fn complete, void *ctx)
{
    return send_async(h, message, complete, ctx, true);
}

esp_err_t claw_im_gateway_send_message(claw_im_gateway_handle_t h, const claw_im_gateway_message_t *message)
{
    if (!message_valid(message)) {
        return ESP_ERR_INVALID_ARG;
    }
    platform_t *p;
    esp_err_t err = claw_im_gateway_check_control(message->control);
    if (err != ESP_OK) {
        return err;
    }
    size_t bytes = message_bytes(message);
    err = acquire(h, message->channel, true, bytes, &p);
    if (err != ESP_OK) {
        return err;
    }
    callback_frame_t frame = {.gateway = h, .previous = callback_frame};
    callback_frame = &frame;
    err = p->ops.is_ready && !p->ops.is_ready(p->user_ctx) ? ESP_ERR_INVALID_STATE
          : claw_im_gateway_check_control(message->control);
    if (err == ESP_OK) {
        err = p->ops.send_message(message, p->user_ctx);
    }
    callback_frame = frame.previous;
    release(h, p, true, bytes);
    return err;
}

static esp_err_t send_media(claw_im_gateway_handle_t h, const claw_im_gateway_media_t *media, bool image)
{
    if (!media || !required(media->channel, CLAW_IM_CHANNEL_BYTES) || !required(media->chat_id, CLAW_IM_CHAT_BYTES) || !required(media->path, CLAW_IM_PATH_BYTES) ||
            !optional(media->caption, CLAW_IM_TEXT_BYTES + 1)) {
        return ESP_ERR_INVALID_ARG;
    }
    platform_t *p;
    esp_err_t err = claw_im_gateway_check_control(media->control);
    if (err != ESP_OK) {
        return err;
    }
    size_t bytes = sizeof(*media) + strlen(media->channel) + strlen(media->chat_id) + strlen(media->path) + 3 +
                   (media->caption ? strlen(media->caption) + 1 : 0);
    err = acquire(h, media->channel, true, bytes, &p);
    if (err != ESP_OK) {
        return err;
    }
    callback_frame_t frame = {.gateway = h, .previous = callback_frame};
    callback_frame = &frame;
    claw_im_gateway_send_media_fn send = image ? p->ops.send_image : p->ops.send_file;
    err = p->ops.is_ready && !p->ops.is_ready(p->user_ctx) ? ESP_ERR_INVALID_STATE
          : !send                                          ? ESP_ERR_NOT_SUPPORTED
          : claw_im_gateway_check_control(media->control);
    if (err == ESP_OK) {
        err = send(media, p->user_ctx);
    }
    callback_frame = frame.previous;
    release(h, p, true, bytes);
    return err;
}

esp_err_t claw_im_gateway_send_image(claw_im_gateway_handle_t h, const claw_im_gateway_media_t *media)
{
    return send_media(h, media, true);
}

esp_err_t claw_im_gateway_send_file(claw_im_gateway_handle_t h, const claw_im_gateway_media_t *media)
{
    return send_media(h, media, false);
}

esp_err_t claw_im_gateway_publish_inbound(claw_im_gateway_handle_t h, const claw_im_gateway_inbound_event_t *event)
{
    if (!event || !required(event->source, CLAW_IM_EVENT_BYTES) || !required(event->chat_id, CLAW_IM_CHAT_BYTES) ||
            !required(event->message_id, CLAW_IM_CHAT_BYTES) || !optional(event->sender_id, CLAW_IM_CHAT_BYTES) ||
            !optional(event->event_type, CLAW_IM_EVENT_BYTES) ||
            !optional(event->content_type, CLAW_IM_CONTENT_TYPE_BYTES) || !optional(event->text, CLAW_IM_TEXT_BYTES + 1) ||
            !optional(event->payload_json, CLAW_IM_TEXT_BYTES + 1)) {
        return ESP_ERR_INVALID_ARG;
    }
    platform_t *p;
    esp_err_t err = acquire(h, event->channel, false, 0, &p);
    if (err != ESP_OK) {
        return err;
    }
    callback_frame_t frame = {.gateway = h, .previous = callback_frame};
    callback_frame = &frame;
    err = h->inbound ? h->inbound(event, h->inbound_ctx) : ESP_ERR_INVALID_STATE;
    callback_frame = frame.previous;
    release(h, p, false, 0);
    return err;
}
