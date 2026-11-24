// Poll admission and inbound effects run on separate owner tasks; queues are intentionally volatile.
#include "wechat_internal.h"
#include "wechat_download.h"
#include "claw_utils_string.h"
#include "claw_utils_time.h"
#include "claw_task.h"
#include "esp_log.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *TAG = "im_wechat";
static void delay(claw_im_wechat_handle_t h, uint32_t ms)
{
    for (uint32_t waited = 0; waited < ms && !atomic_load(&h->stop); waited += WECHAT_IDLE_MS)
        vTaskDelay(pdMS_TO_TICKS(WECHAT_IDLE_MS));
}
// Waits for queue space in slices so redelivered duplicates drain while stop stays responsive.
static bool enqueue(claw_im_wechat_handle_t h, wechat_message_t *m)
{
    for (uint32_t waited = 0; waited < WECHAT_ENQUEUE_MS && !atomic_load(&h->stop); waited += WECHAT_IDLE_MS)
        if (xQueueSend(h->messages, &m, pdMS_TO_TICKS(WECHAT_IDLE_MS)) == pdTRUE)
            return true;
    return false;
}
void wechat_discard_messages(claw_im_wechat_handle_t h)
{
    wechat_message_t *m;
    while (xQueueReceive(h->messages, &m, 0) == pdTRUE)
        wechat_message_delete(m);
}
static esp_err_t poll_once(claw_im_wechat_handle_t h)
{
    cJSON *root = NULL;
    esp_err_t err = claw_im_wechat_api_poll(h->api, h->cursor, h->poll_ms, NULL, &root);
    const cJSON *messages = NULL, *timeout = NULL;
    const char *cursor = NULL;
    char *next = NULL;
    if (err == ESP_OK)
        err = wechat_string(root, "get_updates_buf", CLAW_IM_WECHAT_CURSOR_BYTES, false, &cursor);
    if (err == ESP_OK)
        err = wechat_member(root, "msgs", &messages);
    if (err == ESP_OK && messages && (!cJSON_IsArray(messages) || cJSON_GetArraySize(messages) > WECHAT_POLL_ITEMS))
        err = ESP_ERR_INVALID_RESPONSE;
    if (err == ESP_OK)
        err = wechat_member(root, "longpolling_timeout_ms", &timeout);
    if (err == ESP_OK && timeout &&
        (!cJSON_IsNumber(timeout) || !isfinite(timeout->valuedouble) || timeout->valuedouble <= 0 ||
         timeout->valuedouble > CLAW_IM_WECHAT_HTTP_MAX_TIMEOUT_MS - 5000 ||
         floor(timeout->valuedouble) != timeout->valuedouble))
        err = ESP_ERR_INVALID_RESPONSE;
    if (err == ESP_OK && cursor && !(next = claw_utils_string_dup(cursor)))
        err = ESP_ERR_NO_MEM;
    while (err == ESP_OK && messages && messages->child) {
        if (atomic_load(&h->stop)) {
            err = CLAW_IM_ERR_CANCELLED;
            break;
        }
        cJSON *item = cJSON_DetachItemFromArray((cJSON *)messages, 0);
        wechat_message_t *m = NULL;
        const char *field = NULL;
        err = wechat_message_parse(item, &m, &field);
        if (err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_INVALID_SIZE || err == ESP_ERR_INVALID_ARG) {
            // Malformed messages are rejected without effects; they cannot poison all subsequent updates.
            ESP_LOGW(TAG, "Rejected malformed inbound message: %s (%d), field=%s", esp_err_to_name(err), err,
                     field ? field : "unknown");
            err = ESP_OK;
            continue;
        }
        if (err == ESP_OK && !enqueue(h, m)) {
            wechat_message_delete(m);
            err = ESP_ERR_TIMEOUT;
        }
    }
    if (err == ESP_OK && !atomic_load(&h->stop)) {
        if (next) {
            free(h->cursor);
            h->cursor = next;
            next = NULL;
        }
        if (timeout)
            h->poll_ms = (uint32_t)timeout->valuedouble;
    }
    free(next);
    cJSON_Delete(root);
    return err;
}
void wechat_poll_task(void *ctx)
{
    claw_im_wechat_handle_t h = ctx;
    while (!atomic_load(&h->stop)) {
        if (!atomic_load(&h->started)) {
            delay(h, WECHAT_IDLE_MS);
            continue;
        }
        if (!claw_im_gateway_wait_network(h->gateway, &h->stop))
            break;
        esp_err_t err = poll_once(h);
        if (err != ESP_OK && !atomic_load(&h->stop))
            ESP_LOGW(TAG, "Polling failed: %d", err);
        delay(h, err == ESP_OK ? WECHAT_IDLE_MS : WECHAT_RETRY_MS);
    }
    atomic_store(&h->poll_live, false);
    claw_task_delete(NULL);
}
static uint64_t message_key(const char *chat, const char *id)
{
    uint64_t hash = UINT64_C(1469598103934665603);
    const char *parts[] = {chat, id};
    for (size_t i = 0; i < 2; i++) {
        const unsigned char *p = (const unsigned char *)parts[i];
        do {
            hash ^= *p;
            hash *= UINT64_C(1099511628211);
        } while (*p++);
    }
    return hash ? hash : 1;
}
static esp_err_t publish(claw_im_wechat_handle_t h, const wechat_message_t *m, const char *mime, const char *payload)
{
    if (atomic_load(&h->stop))
        return CLAW_IM_ERR_CANCELLED;
    const claw_im_gateway_inbound_event_t event = {.source = "wechat_gateway",
                                                   .channel = "wechat",
                                                   .chat_id = m->chat,
                                                   .sender_id = m->sender,
                                                   .message_id = m->id,
                                                   .event_type = payload ? "attachment_saved" : "message",
                                                   .content_type = mime,
                                                   .text = payload ? "" : m->text,
                                                   .payload_json = payload,
                                                   .timestamp_ms = claw_utils_time_now_ms()};
    return claw_im_gateway_publish_inbound(h->gateway, &event);
}
typedef struct {
    char directory[CLAW_IM_PATH_BYTES], name[96], path[CLAW_IM_PATH_BYTES];
    char *fallback, *payload;
    size_t bytes;
} saved_t;
static esp_err_t attachment(claw_im_wechat_handle_t h, const wechat_message_t *m, const wechat_attachment_t *a)
{
    saved_t *s = calloc(1, sizeof(*s));
    if (!s)
        return ESP_ERR_NO_MEM;
    esp_err_t err = ESP_OK;
    if (a->param && *a->param) {
        char *encoded = wechat_api_urlencode(a->param);
        if (encoded)
            s->fallback = claw_utils_string_dup_printf("%s/download?encrypted_query_param=%s", h->api->cdn, encoded);
        free(encoded);
        if (!s->fallback)
            err = ESP_ERR_NO_MEM;
    }
    char extension[CLAW_IM_ATTACHMENT_EXT_BYTES], file_id[CLAW_IM_CHAT_BYTES + 8];
    claw_im_attachment_guess_extension(a->url, a->name, a->mime, extension);
    snprintf(file_id, sizeof(file_id), "%s:%u", m->id, a->ordinal);
    if (err == ESP_OK)
        err = claw_im_attachment_build_saved_paths(h->root, "wechat", m->chat, file_id, a->kind, extension,
                                                   s->directory, sizeof(s->directory), s->name, sizeof(s->name),
                                                   s->path, sizeof(s->path));
    const claw_im_gateway_control_t control = {.stop_requested = wechat_stopped, .ctx = h};
    if (err == ESP_OK)
        err = claw_im_wechat_download_file(
            &(claw_im_wechat_download_config_t){.url = a->url && *a->url ? a->url : s->fallback,
                                                .fallback_url = a->url && *a->url ? s->fallback : NULL,
                                                .path = s->path,
                                                .aes_key_base64 = a->key,
                                                .max_plaintext_bytes = h->max_file_bytes,
                                                .control = &control},
            &s->bytes);
    if (err == ESP_OK)
        err = claw_im_attachment_build_payload_json(
            &(claw_im_attachment_payload_config_t){.platform = "wechat",
                                                   .attachment_kind = a->kind,
                                                   .saved_path = s->path,
                                                   .saved_dir = s->directory,
                                                   .saved_name = s->name,
                                                   .original_filename = a->name,
                                                   .mime = a->mime,
                                                   .source_key = "message_id",
                                                   .source_value = m->id,
                                                   .size_bytes = s->bytes,
                                                   .saved_at_ms = claw_utils_time_now_ms()},
            &s->payload);
    if (err == ESP_OK)
        err = publish(h, m, a->mime, s->payload);
    free(s->fallback);
    free(s->payload);
    free(s);
    return err;
}
static esp_err_t process(claw_im_wechat_handle_t h, wechat_message_t *m)
{
    uint64_t key = message_key(m->chat, m->id);
    for (size_t i = 0; i < WECHAT_DEDUP_ITEMS; i++)
        if (h->seen[i] == key)
            return ESP_OK;
    esp_err_t err = wechat_remember_context(h, m->chat, m->context);
    if (err != ESP_OK)
        return err;
    h->seen[h->seen_next] = key;
    h->seen_next = (h->seen_next + 1) % WECHAT_DEDUP_ITEMS;
    if (*m->text)
        err = publish(h, m, "text", NULL);
    for (size_t i = 0; err == ESP_OK && h->enable_attachments && i < m->attachment_count; i++)
        err = attachment(h, m, &m->attachments[i]);
    return err;
}
void wechat_inbound_task(void *ctx)
{
    claw_im_wechat_handle_t h = ctx;
    while (!atomic_load(&h->stop)) {
        if (!atomic_load(&h->started)) {
            delay(h, WECHAT_IDLE_MS);
            continue;
        }
        wechat_message_t *m = NULL;
        if (xQueueReceive(h->messages, &m, pdMS_TO_TICKS(WECHAT_IDLE_MS)) != pdTRUE)
            continue;
        esp_err_t err = atomic_load(&h->stop) ? CLAW_IM_ERR_CANCELLED : process(h, m);
        if (err != ESP_OK && !atomic_load(&h->stop))
            ESP_LOGW(TAG, "Inbound processing failed: %d", err);
        wechat_message_delete(m);
    }
    atomic_store(&h->inbound_live, false);
    claw_task_delete(NULL);
}
