// Native channel dispatch with explicit ownership, bounded admission and callback leases.
#include "claw_im_gateway.h"
#include <stdlib.h>
#include <string.h>
#include "claw_task.h"
#include "esp_timer.h"
#include "freertos/semphr.h"

#define DEFAULT_PLATFORMS 8
#define MAX_PLATFORMS 32
#define DRAIN_POLL_MS 10

esp_err_t claw_im_gateway_check_control(const claw_im_gateway_control_t *control)
{
    if (!control)
        return ESP_OK;
    if (control->deadline_us && esp_timer_get_time() >= control->deadline_us)
        return ESP_ERR_TIMEOUT;
    return control->stop_requested && control->stop_requested(control->ctx) ? CLAW_IM_ERR_CANCELLED : ESP_OK;
}
uint32_t claw_im_gateway_remaining_ms(const claw_im_gateway_control_t *control, uint32_t maximum_ms)
{
    if (claw_im_gateway_check_control(control) != ESP_OK)
        return 0;
    if (!control || !control->deadline_us)
        return maximum_ms;
    int64_t remaining = (control->deadline_us - esp_timer_get_time()) / 1000;
    if (remaining <= 0)
        return 0;
    return remaining < maximum_ms ? (uint32_t)remaining : maximum_ms;
}

typedef struct {
    bool used, enabled, sending;
    size_t leases;
    char channel[CLAW_IM_CHANNEL_BYTES];
    claw_im_gateway_platform_ops_t ops;
    void *user_ctx;
} platform_t;
struct claw_im_gateway_t {
    SemaphoreHandle_t mutex;
    platform_t *platforms;
    size_t capacity;
    bool stopping;
    claw_im_gateway_inbound_handler_fn inbound;
    void *inbound_ctx;
};
typedef struct callback_frame_t {
    claw_im_gateway_handle_t gateway;
    struct callback_frame_t *previous;
} callback_frame_t;
static _Thread_local callback_frame_t *callback_frame;
static bool inside_callback(claw_im_gateway_handle_t h)
{
    for (callback_frame_t *frame = callback_frame; frame; frame = frame->previous)
        if (frame->gateway == h)
            return true;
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
    for (size_t i = 0; i < h->capacity; ++i)
        if (h->platforms[i].used && !strcmp(h->platforms[i].channel, channel))
            return &h->platforms[i];
    return NULL;
}
esp_err_t claw_im_gateway_create(const claw_im_gateway_config_t *config, claw_im_gateway_handle_t *out)
{
    if (!config || !out || config->max_platforms > MAX_PLATFORMS)
        return ESP_ERR_INVALID_ARG;
    *out = NULL;
    claw_im_gateway_handle_t h = calloc(1, sizeof(*h));
    if (!h)
        return ESP_ERR_NO_MEM;
    h->capacity = config->max_platforms ? config->max_platforms : DEFAULT_PLATFORMS;
    h->platforms = calloc(h->capacity, sizeof(*h->platforms));
    h->mutex = xSemaphoreCreateMutex();
    if (!h->platforms || !h->mutex) {
        if (h->mutex)
            vSemaphoreDelete(h->mutex);
        free(h->platforms);
        free(h);
        return ESP_ERR_NO_MEM;
    }
    h->inbound = config->inbound_handler;
    h->inbound_ctx = config->inbound_user_ctx;
    *out = h;
    return ESP_OK;
}
esp_err_t claw_im_gateway_register_platform(claw_im_gateway_handle_t h, const claw_im_gateway_platform_config_t *config)
{
    if (!h || !config || !required(config->channel, CLAW_IM_CHANNEL_BYTES) || !config->ops ||
        !config->ops->send_message)
        return ESP_ERR_INVALID_ARG;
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
    for (size_t i = 0; i < h->capacity; ++i)
        if (!h->platforms[i].used) {
            p = &h->platforms[i];
            break;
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
    if (!h || !required(channel, CLAW_IM_CHANNEL_BYTES))
        return ESP_ERR_INVALID_ARG;
    lock(h);
    platform_t *p = find(h, channel);
    esp_err_t err = !p ? ESP_ERR_NOT_FOUND : p->leases ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK)
        memset(p, 0, sizeof(*p));
    unlock(h);
    return err;
}
esp_err_t claw_im_gateway_set_platform_enabled(claw_im_gateway_handle_t h, const char *channel, bool enabled)
{
    if (!h || !required(channel, CLAW_IM_CHANNEL_BYTES))
        return ESP_ERR_INVALID_ARG;
    lock(h);
    platform_t *p = find(h, channel);
    esp_err_t err = !p ? ESP_ERR_NOT_FOUND : enabled && h->stopping ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK)
        p->enabled = enabled;
    unlock(h);
    return err;
}
static esp_err_t wait_idle(claw_im_gateway_handle_t h, const char *channel, uint32_t timeout_ms)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        size_t active = 0;
        lock(h);
        for (size_t i = 0; i < h->capacity; ++i)
            if (h->platforms[i].used && (!channel || !strcmp(channel, h->platforms[i].channel)))
                active += h->platforms[i].leases;
        unlock(h);
        if (!active)
            return ESP_OK;
        if (esp_timer_get_time() >= deadline)
            return ESP_ERR_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(DRAIN_POLL_MS));
    }
}
esp_err_t claw_im_gateway_drain_platform(claw_im_gateway_handle_t h, const char *channel, uint32_t timeout_ms)
{
    if (!h)
        return ESP_ERR_INVALID_ARG;
    if (inside_callback(h))
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = claw_im_gateway_set_platform_enabled(h, channel, false);
    return err == ESP_OK ? wait_idle(h, channel, timeout_ms) : err;
}
esp_err_t claw_im_gateway_stop(claw_im_gateway_handle_t h, uint32_t timeout_ms)
{
    if (!h)
        return ESP_ERR_INVALID_ARG;
    if (inside_callback(h))
        return ESP_ERR_INVALID_STATE;
    lock(h);
    h->stopping = true;
    unlock(h);
    return wait_idle(h, NULL, timeout_ms);
}
esp_err_t claw_im_gateway_delete(claw_im_gateway_handle_t h)
{
    if (!h)
        return ESP_OK;
    lock(h);
    bool busy = !h->stopping;
    for (size_t i = 0; i < h->capacity; ++i)
        busy |= h->platforms[i].used;
    unlock(h);
    if (busy)
        return ESP_ERR_INVALID_STATE;
    vSemaphoreDelete(h->mutex);
    free(h->platforms);
    free(h);
    return ESP_OK;
}
static esp_err_t acquire(claw_im_gateway_handle_t h, const char *channel, bool sending, platform_t **out)
{
    if (!h || !required(channel, CLAW_IM_CHANNEL_BYTES))
        return ESP_ERR_INVALID_ARG;
    lock(h);
    platform_t *p = find(h, channel);
    esp_err_t err = h->stopping                              ? ESP_ERR_INVALID_STATE
                    : !p                                     ? ESP_ERR_NOT_FOUND
                    : !p->enabled || (sending && p->sending) ? ESP_ERR_INVALID_STATE
                                                             : ESP_OK;
    if (err == ESP_OK) {
        ++p->leases;
        if (sending)
            p->sending = true;
        *out = p;
    }
    unlock(h);
    return err;
}
static void release(claw_im_gateway_handle_t h, platform_t *p, bool sending)
{
    lock(h);
    --p->leases;
    if (sending)
        p->sending = false;
    unlock(h);
}
bool claw_im_gateway_channel_is_available(claw_im_gateway_handle_t h, const char *channel)
{
    platform_t *p;
    if (acquire(h, channel, false, &p) != ESP_OK)
        return false;
    callback_frame_t frame = {.gateway = h, .previous = callback_frame};
    callback_frame = &frame;
    bool ready = !p->ops.is_ready || p->ops.is_ready(p->user_ctx);
    callback_frame = frame.previous;
    release(h, p, false);
    return ready;
}
esp_err_t claw_im_gateway_send_message(claw_im_gateway_handle_t h, const claw_im_gateway_message_t *message)
{
    if (!message || !required(message->chat_id, CLAW_IM_CHAT_BYTES) ||
        !required(message->message, CLAW_IM_TEXT_BYTES + 1) || !optional(message->message_id, CLAW_IM_CHAT_BYTES) ||
        !optional(message->event_type, CLAW_IM_EVENT_BYTES) || !optional(message->link_url, CLAW_IM_LINK_URL_BYTES) ||
        !optional(message->link_label, CLAW_IM_LINK_LABEL_BYTES))
        return ESP_ERR_INVALID_ARG;
    platform_t *p;
    esp_err_t err = claw_im_gateway_check_control(message->control);
    if (err != ESP_OK)
        return err;
    err = acquire(h, message->channel, true, &p);
    if (err != ESP_OK)
        return err;
    callback_frame_t frame = {.gateway = h, .previous = callback_frame};
    callback_frame = &frame;
    err = p->ops.is_ready && !p->ops.is_ready(p->user_ctx) ? ESP_ERR_INVALID_STATE
                                                           : claw_im_gateway_check_control(message->control);
    if (err == ESP_OK)
        err = p->ops.send_message(message, p->user_ctx);
    callback_frame = frame.previous;
    release(h, p, true);
    return err;
}
static esp_err_t send_media(claw_im_gateway_handle_t h, const claw_im_gateway_media_t *media, bool image)
{
    if (!media || !required(media->chat_id, CLAW_IM_CHAT_BYTES) || !required(media->path, CLAW_IM_PATH_BYTES) ||
        !optional(media->caption, CLAW_IM_TEXT_BYTES + 1))
        return ESP_ERR_INVALID_ARG;
    platform_t *p;
    esp_err_t err = claw_im_gateway_check_control(media->control);
    if (err != ESP_OK)
        return err;
    err = acquire(h, media->channel, true, &p);
    if (err != ESP_OK)
        return err;
    callback_frame_t frame = {.gateway = h, .previous = callback_frame};
    callback_frame = &frame;
    claw_im_gateway_send_media_fn send = image ? p->ops.send_image : p->ops.send_file;
    err = p->ops.is_ready && !p->ops.is_ready(p->user_ctx) ? ESP_ERR_INVALID_STATE
          : !send                                          ? ESP_ERR_NOT_SUPPORTED
                                                           : claw_im_gateway_check_control(media->control);
    if (err == ESP_OK)
        err = send(media, p->user_ctx);
    callback_frame = frame.previous;
    release(h, p, true);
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
    if (!event || !required(event->source_cap, CLAW_IM_EVENT_BYTES) || !required(event->chat_id, CLAW_IM_CHAT_BYTES) ||
        !required(event->message_id, CLAW_IM_CHAT_BYTES) || !optional(event->sender_id, CLAW_IM_CHAT_BYTES) ||
        !optional(event->event_type, CLAW_IM_EVENT_BYTES) ||
        !optional(event->content_type, CLAW_IM_CONTENT_TYPE_BYTES) || !optional(event->text, CLAW_IM_TEXT_BYTES + 1) ||
        !optional(event->payload_json, CLAW_IM_TEXT_BYTES + 1))
        return ESP_ERR_INVALID_ARG;
    platform_t *p;
    esp_err_t err = acquire(h, event->channel, false, &p);
    if (err != ESP_OK)
        return err;
    callback_frame_t frame = {.gateway = h, .previous = callback_frame};
    callback_frame = &frame;
    err = h->inbound ? h->inbound(event, h->inbound_ctx) : ESP_ERR_INVALID_STATE;
    callback_frame = frame.previous;
    release(h, p, false);
    return err;
}
