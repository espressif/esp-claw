/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Ingress worker owns deduplication and bounded attachment processing; SDK callbacks never perform downloads.
#include "qq_internal.h"
#include "claw_json.h"
#include "claw_task.h"
#include "claw_utils_string.h"
#include "claw_utils_time.h"
#include "esp_log.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define QQ_ATTACHMENTS_PER_MESSAGE 16
#define QQ_URL_BYTES 2048
#define QQ_FNV_OFFSET UINT64_C(14695981039346656037)
#define QQ_FNV_PRIME UINT64_C(1099511628211)
static const char *TAG = "im_qq";
typedef struct {
    char chat[CLAW_IM_CHAT_BYTES];
    char id[CLAW_IM_CHAT_BYTES];
    const char *sender, *message, *text;
    unsigned attachment_index;
} message_t;
typedef struct {
    char url[QQ_URL_BYTES], directory[CLAW_IM_PATH_BYTES], path[CLAW_IM_PATH_BYTES], name[96];
    char extension[CLAW_IM_ATTACHMENT_EXT_BYTES];
    char *key, *payload;
} saved_t;
static const char *string(cJSON *root, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, key));
}

static uint64_t fnv1a(uint64_t hash, const char *text)
{
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        hash ^= *p;
        hash *= QQ_FNV_PRIME;
    }
    return hash;
}

static uint64_t message_hash(const message_t *message)
{
    uint64_t hash = QQ_FNV_OFFSET;
    const char *parts[] = {message->chat, message->message};
    for (size_t i = 0; i < 2; ++i) {
        hash = fnv1a(hash, parts[i]);
        hash ^= 0;
        hash *= QQ_FNV_PRIME;
    }
    return hash ? hash : 1;
}

// QQ message ids (~117 bytes) exceed the shared IM id limit; long ids map to a stable digest.
static void normalize_id(const char *id, char *out, size_t size)
{
    if (strlen(id) < size) {
        strcpy(out, id);
    } else {
        snprintf(out, size, "qq-%016" PRIx64, fnv1a(QQ_FNV_OFFSET, id));
    }
}

void qq_discard_frames(claw_im_qq_handle_t h)
{
    char *frame;
    while (xQueueReceive(h->frames, &frame, 0) == pdTRUE) {
        free(frame);
    }
}

static esp_err_t save_attachment(claw_im_qq_handle_t h, message_t *message, cJSON *item)
{
    const char *url = string(item, "url"), *filename = string(item, "filename"), *mime = string(item, "content_type");
    if (!url || !*url) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if ((filename && strlen(filename) >= CLAW_IM_PATH_BYTES) || (mime && strlen(mime) > 128)) {
        return ESP_ERR_INVALID_SIZE;
    }
    bool image = mime && !strncmp(mime, "image/", 6);
    const char *kind = image ? "image" : "file";
    saved_t *s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_im_attachment_normalize_url(url, s->url, sizeof(s->url)) ? ESP_OK : ESP_ERR_INVALID_ARG;
    // Different attachments in one message must not overwrite an earlier published file reference.
    s->key = claw_utils_string_dup_printf("%s:%u", message->message, message->attachment_index++);
    if (!s->key) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        claw_im_attachment_guess_extension(s->url, filename, mime, s->extension);
        err = claw_im_attachment_build_saved_paths(h->root, "qq", message->chat, s->key, kind, s->extension,
                                                   s->directory, sizeof(s->directory), s->name, sizeof(s->name),
                                                   s->path, sizeof(s->path));
    }
    qq_control_t control;
    qq_control_init(&control, h, NULL, IM_HTTP_REQUEST_MS);
    claw_im_attachment_download_result_t download = {0};
    if (err == ESP_OK) {
        err = claw_im_attachment_download(
        &(claw_im_attachment_download_config_t) {
            .url = s->url, .path = s->path, .max_bytes = h->max_file_bytes, .control = &control.control
        },
        &download);
    }
    if (err == ESP_OK) {
        const claw_im_attachment_payload_config_t payload = {.platform = "qq",
                                                             .attachment_kind = kind,
                                                             .saved_path = s->path,
                                                             .saved_dir = s->directory,
                                                             .saved_name = s->name,
                                                             .original_filename = filename,
                                                             .mime = mime,
                                                             .caption = "",
                                                             .source_key = "attachment_url",
                                                             .source_value = s->url,
                                                             .size_bytes = download.size_bytes,
                                                             .saved_at_ms = claw_utils_time_now_ms()
                                                            };
        err = claw_im_attachment_build_payload_json(&payload, &s->payload);
    }
    if (err == ESP_OK) {
        const claw_im_gateway_inbound_event_t event = {.source = "qq_gateway",
                                                       .channel = "qq",
                                                       .chat_id = message->chat,
                                                       .sender_id = message->sender,
                                                       .message_id = message->message,
                                                       .event_type = "attachment_saved",
                                                       .content_type = kind,
                                                       .text = "",
                                                       .payload_json = s->payload,
                                                       .timestamp_ms = claw_utils_time_now_ms()
                                                      };
        err = claw_im_gateway_publish_inbound(h->gateway, &event);
    }
    free(s->key);
    free(s->payload);
    free(s);
    return err;
}

static void attachments(claw_im_qq_handle_t h, message_t *message, cJSON *data)
{
    static const char *const fields[] = {"attachments", "audio", "audios", "voice", "voices", "record",
                                         "records",     "file",  "files",  "video", "videos"
                                        };
    unsigned count = 0;
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]) && !atomic_load(&h->stop); ++i) {
        cJSON *field = cJSON_GetObjectItemCaseSensitive(data, fields[i]);
        cJSON *item = cJSON_IsArray(field) ? field->child : field;
        while (item && !atomic_load(&h->stop)) {
            if (count++ >= QQ_ATTACHMENTS_PER_MESSAGE) {
                ESP_LOGW(TAG, "Attachment count limit reached");
                return;
            }
            esp_err_t err = cJSON_IsObject(item) ? save_attachment(h, message, item) : ESP_ERR_INVALID_RESPONSE;
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Attachment processing failed: %s", esp_err_to_name(err));
            }
            item = cJSON_IsArray(field) ? item->next : NULL;
        }
    }
}

static esp_err_t dispatch(claw_im_qq_handle_t h, cJSON *root)
{
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "d");
    const char *kind = string(root, "t"), *id = string(data, "id"), *target = NULL, *sender = NULL, *prefix = NULL;
    cJSON *author = cJSON_GetObjectItemCaseSensitive(data, "author");
    if (!kind || !id || !*id) {
        ESP_LOGW(TAG, "Missing %s message id", kind ? kind : "event");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!strcmp(kind, "C2C_MESSAGE_CREATE")) {
        target = string(author, "user_openid");
        sender = target;
        prefix = "c2c:";
    } else if (!strcmp(kind, "GROUP_AT_MESSAGE_CREATE")) {
        target = string(data, "group_openid");
        sender = string(author, "member_openid");
        prefix = "group:";
    } else {
        return ESP_ERR_NOT_SUPPORTED;
    }
    const char *text = string(data, "content");
    if (!target || !*target || strlen(target) + strlen(prefix) >= CLAW_IM_CHAT_BYTES ||
            (sender && strlen(sender) >= CLAW_IM_CHAT_BYTES) || (text && strlen(text) > CLAW_IM_TEXT_BYTES)) {
        ESP_LOGW(TAG, "Invalid %s fields: target=%u sender=%u text=%u bytes", kind, target ? (unsigned)strlen(target) : 0,
                 sender ? (unsigned)strlen(sender) : 0, text ? (unsigned)strlen(text) : 0);
        return ESP_ERR_INVALID_SIZE;
    }
    message_t *message = calloc(1, sizeof(*message));
    if (!message) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(message->chat, sizeof(message->chat), "%s%s", prefix, target);
    message->sender = sender ? sender : "";
    normalize_id(id, message->id, sizeof(message->id));
    message->message = message->id;
    message->text = text ? text : "";
    uint64_t hash = message_hash(message);
    for (size_t i = 0; i < QQ_DEDUP_ITEMS; ++i) {
        if (h->seen[i] == hash) {
            free(message);
            return ESP_OK;
        }
    }
    esp_err_t err = ESP_OK;
    if (text && *text) {
        const claw_im_gateway_inbound_event_t event = {.source = "qq_gateway",
                                                       .channel = "qq",
                                                       .chat_id = message->chat,
                                                       .sender_id = message->sender,
                                                       .message_id = message->message,
                                                       .event_type = "message",
                                                       .content_type = "text",
                                                       .text = text,
                                                       .timestamp_ms = claw_utils_time_now_ms()
                                                      };
        err = claw_im_gateway_publish_inbound(h->gateway, &event);
    }
    // Do not automatically replay a partially processed message or attachments on publication failure.
    h->seen[h->seen_next] = hash;
    h->seen_next = (h->seen_next + 1) % QQ_DEDUP_ITEMS;
    if (h->enable_attachments) {
        attachments(h, message, data);
    }
    free(message);
    return err;
}

void qq_inbound_task(void *ctx)
{
    claw_im_qq_handle_t h = ctx;
    while (!atomic_load(&h->stop) && !atomic_load(&h->started)) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    while (!atomic_load(&h->stop)) {
        char *frame = NULL;
        if (xQueueReceive(h->frames, &frame, pdMS_TO_TICKS(100)) != pdTRUE) {
            continue;
        }
        if (!atomic_load(&h->stop)) {
            cJSON *root = claw_json_parse_bounded(frame, strlen(frame), QQ_FRAME_BYTES);
            esp_err_t err = root ? dispatch(h, root) : ESP_ERR_INVALID_RESPONSE;
            cJSON_Delete(root);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Ingress rejected: %s", esp_err_to_name(err));
            }
        }
        free(frame);
    }
    atomic_store(&h->inbound_live, false);
    claw_task_delete(NULL);
}
