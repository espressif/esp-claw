/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// One worker owns message de-duplication and downloads; SDK callbacks never perform these effects.
#include "feishu_internal.h"
#include "claw_json.h"
#include "claw_task.h"
#include "claw_utils_string.h"
#include "claw_utils_time.h"
#include "esp_log.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *TAG = "im_feishu";
typedef struct {
    const char *chat, *sender, *id;
} inbound_t;
typedef struct {
    char directory[CLAW_IM_PATH_BYTES], name[96], path[CLAW_IM_PATH_BYTES], staging[CLAW_IM_PATH_BYTES];
    char extension[CLAW_IM_ATTACHMENT_EXT_BYTES];
    char *key, *payload;
    claw_im_attachment_download_result_t result;
} saved_t;
static const char *string(cJSON *object, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
}

static bool id_valid(const char *text)
{
    return text && *text && strlen(text) < CLAW_IM_CHAT_BYTES;
}

static uint64_t message_key(const char *chat, const char *id)
{
    uint64_t hash = UINT64_C(1469598103934665603);
    const char *parts[] = {chat, "\n", id};
    for (size_t i = 0; i < 3; i++) {
        for (const unsigned char *p = (const unsigned char *)parts[i]; *p; p++) {
            hash ^= *p;
            hash *= UINT64_C(1099511628211);
        }
    }
    return hash ? hash : 1;
}

static esp_err_t publish(claw_im_feishu_handle_t h, const inbound_t *m, const char *text, const char *kind,
                         const char *payload)
{
    if (atomic_load(&h->stop)) {
        return CLAW_IM_ERR_CANCELLED;
    }
    const claw_im_gateway_inbound_event_t event = {.source = "feishu_gateway",
                                                   .channel = "feishu",
                                                   .chat_id = m->chat,
                                                   .sender_id = m->sender,
                                                   .message_id = m->id,
                                                   .event_type = payload ? "attachment_saved" : "message",
                                                   .content_type = kind,
                                                   .text = text ? text : "",
                                                   .payload_json = payload,
                                                   .timestamp_ms = claw_utils_time_now_ms()
                                                  };
    return claw_im_gateway_publish_inbound(h->gateway, &event);
}

static esp_err_t save_attachment(claw_im_feishu_handle_t h, const inbound_t *m, const feishu_attachment_t *a)
{
    if (atomic_load(&h->stop)) {
        return CLAW_IM_ERR_CANCELLED;
    }
    if (!h->enable_attachments) {
        return ESP_OK;
    }
    saved_t *s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    s->key = claw_utils_string_dup_printf("%s:%s", m->id, a->key);
    esp_err_t err = s->key ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = claw_im_attachment_build_saved_paths(h->root, "feishu", m->chat, s->key, "transfer", ".bin", s->directory,
                                                   sizeof(s->directory), s->name, sizeof(s->name), s->staging,
                                                   sizeof(s->staging));
    }
    if (err == ESP_OK) {
        err = claw_im_feishu_api_download(h->api,
        &(claw_im_feishu_resource_config_t) {
            .message_id = m->id,
            .resource_key = a->key,
            .kind = a->kind,
            .path = s->staging,
            .max_bytes = h->max_file_bytes
        },
        &s->result);
    }
    bool owns_staging = err == ESP_OK;
    if (err == ESP_OK) {
        claw_im_attachment_guess_extension(NULL, a->name, s->result.mime, s->extension);
        err = claw_im_attachment_build_saved_paths(h->root, "feishu", m->chat, s->key, a->kind, s->extension,
                                                   s->directory, sizeof(s->directory), s->name, sizeof(s->name),
                                                   s->path, sizeof(s->path));
    }
    if (err == ESP_OK && atomic_load(&h->stop)) {
        err = CLAW_IM_ERR_CANCELLED;
    }
    if (err == ESP_OK && rename(s->staging, s->path)) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK && owns_staging) {
        remove(s->staging);
    }
    if (err == ESP_OK) {
        err = claw_im_attachment_build_payload_json(
        &(claw_im_attachment_payload_config_t) {
            .platform = "feishu",
            .attachment_kind = a->kind,
            .saved_path = s->path,
            .saved_dir = s->directory,
            .saved_name = s->name,
            .original_filename = a->name,
            .mime = s->result.mime,
            .caption = "",
            .source_key = "resource_key",
            .source_value = a->key,
            .size_bytes = s->result.size_bytes,
            .saved_at_ms = claw_utils_time_now_ms()
        },
        &s->payload);
    }
    if (err == ESP_OK) {
        err = publish(h, m, "", a->kind, s->payload);
    }
    free(s->key);
    free(s->payload);
    free(s);
    return err;
}

static esp_err_t process(claw_im_feishu_handle_t h, cJSON *root)
{
    const char *event_type = string(cJSON_GetObjectItemCaseSensitive(root, "header"), "event_type");
    if (!event_type) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!strcmp(event_type, "card.action.trigger")) {
        cJSON *event = cJSON_GetObjectItemCaseSensitive(root, "event");
        cJSON *value = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(event, "action"), "value");
        cJSON *context = cJSON_GetObjectItemCaseSensitive(event, "context");
        const char *operator_id = string(cJSON_GetObjectItemCaseSensitive(event, "operator"), "open_id");
        const char *chat_id = string(context, "open_chat_id"), *id = string(context, "open_message_id");
        const char *data = string(value, "approval");
        if (!data) {
            return ESP_OK;
        }
        if (!id_valid(operator_id) || !id_valid(chat_id) || !id_valid(id)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        // Direct messages are keyed by open_id, group messages by open_chat_id.
        const claw_im_gateway_inbound_event_t callback = {
            .source = "feishu_gateway", .channel = "feishu", .event_type = CLAW_IM_APPROVAL_EVENT,
            .chat_id = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(value, "direct")) ? operator_id : chat_id,
            .sender_id = operator_id, .message_id = id, .text = data
        };
        return claw_im_gateway_publish_inbound(h->gateway, &callback);
    }
    if (strcmp(event_type, "im.message.receive_v1")) {
        return ESP_OK;
    }
    cJSON *event = cJSON_GetObjectItemCaseSensitive(root, "event");
    cJSON *message = cJSON_GetObjectItemCaseSensitive(event, "message");
    cJSON *sender = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(event, "sender"), "sender_id");
    const char *chat = string(message, "chat_id"), *id = string(message, "message_id"),
                *open_id = string(sender, "open_id");
    const char *type = string(message, "message_type"), *raw = string(message, "content"),
                *chat_type = string(message, "chat_type");
    if (!id_valid(chat) || !id_valid(id) || (open_id && strlen(open_id) >= CLAW_IM_CHAT_BYTES) || !type || !raw) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    inbound_t in = {.chat = chat, .sender = open_id ? open_id : "", .id = id};
    if (chat_type && !strcmp(chat_type, "p2p") && id_valid(open_id)) {
        in.chat = open_id;
    }
    uint64_t key = message_key(in.chat, id);
    for (size_t i = 0; i < FEISHU_DEDUP_ITEMS; i++) {
        if (h->seen[i] == key) {
            return ESP_OK;
        }
    }
    cJSON *content = claw_json_parse_bounded(raw, strlen(raw), CLAW_IM_FEISHU_FRAME_BYTES);
    if (!cJSON_IsObject(content)) {
        cJSON_Delete(content);
        return ESP_ERR_INVALID_RESPONSE;
    }
    feishu_post_t *post = calloc(1, sizeof(*post));
    if (!post) {
        cJSON_Delete(content);
        return ESP_ERR_NO_MEM;
    }
    const char *text = NULL;
    esp_err_t err = ESP_OK;
    if (!strcmp(type, "text")) {
        text = string(content, "text");
        if (!text) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    } else if (!strcmp(type, "post")) {
        err = feishu_post_parse(content, post);
        text = post->text;
    } else if (!strcmp(type, "image") || !strcmp(type, "file")) {
        const char *resource = string(content, !strcmp(type, "image") ? "image_key" : "file_key");
        const char *name = string(content, "file_name");
        if (!resource || !*resource || strlen(resource) >= 256 || (name && strlen(name) >= 256)) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else {
            post->attachments[post->attachment_count++] = (feishu_attachment_t) {
                type, resource, name ? name : ""
            };
        }
    }
    if (err == ESP_OK) {
        // The remote acknowledgement is volatile queue admission, not exactly-once durable delivery.
        h->seen[h->seen_next] = key;
        h->seen_next = (h->seen_next + 1) % FEISHU_DEDUP_ITEMS;
        if (text) {
            if (!strncmp(text, "@_user_1 ", 9)) {
                text += 9;
            }
            while (*text == ' ' || *text == '\n') {
                text++;
            }
            if (*text) {
                err = publish(h, &in, text, "text", NULL);
            }
        }
        for (size_t i = 0; err == ESP_OK && i < post->attachment_count; i++) {
            err = save_attachment(h, &in, &post->attachments[i]);
        }
    }
    free(post->text);
    free(post);
    cJSON_Delete(content);
    return err;
}

void feishu_discard_frames(claw_im_feishu_handle_t h)
{
    char *frame;
    while (xQueueReceive(h->frames, &frame, 0) == pdTRUE) {
        free(frame);
    }
}

void feishu_inbound_task(void *ctx)
{
    claw_im_feishu_handle_t h = ctx;
    while (!atomic_load(&h->stop) && !atomic_load(&h->started)) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    while (!atomic_load(&h->stop)) {
        char *frame = NULL;
        if (xQueueReceive(h->frames, &frame, pdMS_TO_TICKS(50)) != pdTRUE) {
            continue;
        }
        cJSON *root = claw_json_parse_bounded(frame, strlen(frame), CLAW_IM_FEISHU_FRAME_BYTES);
        esp_err_t err = root ? process(h, root) : ESP_ERR_INVALID_RESPONSE;
        cJSON_Delete(root);
        free(frame);
        if (err != ESP_OK && !atomic_load(&h->stop)) {
            ESP_LOGW(TAG, "Inbound processing failed: %s", esp_err_to_name(err));
        }
    }
    atomic_store(&h->inbound_live, false);
    claw_task_delete(NULL);
}
