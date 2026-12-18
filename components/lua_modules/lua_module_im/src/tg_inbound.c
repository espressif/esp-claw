/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Telegram polling, bounded attachment handoff, and ingress publication. No Lua or Agent dependencies.
#include "tg_internal.h"
#include "claw_task.h"
#include "claw_utils_string.h"
#include "claw_utils_time.h"
#include "esp_log.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TG_RETRY_MS 3000
#define TG_FILE_ID_BYTES 1024
#define TG_REMOTE_PATH_BYTES 1024
#define TG_SAFE_ID INT64_C(9007199254740991)
static const char *TAG = "im_tg";
typedef struct {
    char chat[32], sender[32], message[32];
    const char *kind, *content_type;
    char *file_id, *filename, *mime, *caption;
} attachment_t;
typedef struct {
    char directory[CLAW_IM_PATH_BYTES], name[96], path[CLAW_IM_PATH_BYTES];
    char extension[CLAW_IM_ATTACHMENT_EXT_BYTES];
    char *url, *payload;
} saved_t;
static void free_job(attachment_t *job)
{
    if (!job) {
        return;
    }
    free(job->file_id);
    free(job->filename);
    free(job->mime);
    free(job->caption);
    free(job);
}

void tg_discard_attachments(claw_im_tg_handle_t h)
{
    attachment_t *job;
    while (xQueueReceive(h->attachments, &job, 0) == pdTRUE) {
        free_job(job);
    }
}

static const char *string(cJSON *root, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, key));
}

static bool id(cJSON *value, int64_t *out)
{
    if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) || fabs(value->valuedouble) > (double)TG_SAFE_ID ||
            floor(value->valuedouble) != value->valuedouble) {
        return false;
    }
    *out = (int64_t)value->valuedouble;
    return true;
}

static esp_err_t queue_attachment(claw_im_tg_handle_t h, cJSON *part, const attachment_t *source, const char *caption)
{
    const char *file_id = string(part, "file_id"), *filename = string(part, "file_name"),
                *mime = string(part, "mime_type");
    if (!file_id || !file_id[0] || strlen(file_id) > TG_FILE_ID_BYTES ||
            (filename && strlen(filename) >= CLAW_IM_PATH_BYTES) || (mime && strlen(mime) > 128) ||
            (caption && strlen(caption) > TG_TEXT_CHUNK_BYTES)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    attachment_t *job = malloc(sizeof(*job));
    if (!job) {
        return ESP_ERR_NO_MEM;
    }
    *job = *source;
    job->file_id = strdup(file_id);
    job->filename = strdup(filename ? filename : "");
    job->mime = strdup(mime ? mime : "");
    job->caption = strdup(caption ? caption : "");
    if (!job->file_id || !job->filename || !job->mime || !job->caption) {
        free_job(job);
        return ESP_ERR_NO_MEM;
    }
    if (xQueueSend(h->attachments, &job, 0) != pdTRUE) {
        free_job(job);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t handle_message(claw_im_tg_handle_t h, cJSON *message)
{
    int64_t chat, sender = 0, message_id;
    cJSON *from = cJSON_GetObjectItemCaseSensitive(message, "from");
    if (!id(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(message, "chat"), "id"), &chat) ||
            !id(cJSON_GetObjectItemCaseSensitive(message, "message_id"), &message_id) || message_id < 0 ||
            (from && !id(cJSON_GetObjectItemCaseSensitive(from, "id"), &sender))) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    attachment_t *job = calloc(1, sizeof(*job));
    if (!job) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(job->chat, sizeof(job->chat), "%" PRId64, chat);
    snprintf(job->sender, sizeof(job->sender), "%" PRId64, sender);
    snprintf(job->message, sizeof(job->message), "%" PRId64, message_id);
    esp_err_t err = ESP_OK;
    cJSON *photos = cJSON_GetObjectItemCaseSensitive(message, "photo");
    cJSON *document = cJSON_GetObjectItemCaseSensitive(message, "document");
    if (h->enable_attachments && cJSON_IsArray(photos) && cJSON_GetArraySize(photos)) {
        job->kind = "photo";
        job->content_type = "image";
        err = queue_attachment(h, cJSON_GetArrayItem(photos, cJSON_GetArraySize(photos) - 1), job,
                               string(message, "caption"));
    } else if (h->enable_attachments && cJSON_IsObject(document)) {
        job->kind = "document";
        job->content_type = "file";
        err = queue_attachment(h, document, job, string(message, "caption"));
    } else {
        const char *text = string(message, "text");
        if (text && text[0]) {
            const claw_im_gateway_inbound_event_t event = {.source = "tg_gateway",
                                                           .channel = "telegram",
                                                           .chat_id = job->chat,
                                                           .sender_id = from && !cJSON_GetObjectItemCaseSensitive(message, "sender_chat") ? job->sender : "",
                                                           .message_id = job->message,
                                                           .event_type = "message",
                                                           .content_type = "text",
                                                           .text = text,
                                                           .timestamp_ms = claw_utils_time_now_ms()
                                                          };
            err = claw_im_gateway_publish_inbound(h->gateway, &event);
        }
    }
    free(job);
    return err;
}

static esp_err_t handle_callback(claw_im_tg_handle_t h, cJSON *query)
{
    cJSON *message = cJSON_GetObjectItemCaseSensitive(query, "message");
    cJSON *from = cJSON_GetObjectItemCaseSensitive(query, "from");
    const char *key = string(query, "id"), *data = string(query, "data");
    int64_t chat, sender;
    if (!key || !*key || !data || !id(cJSON_GetObjectItemCaseSensitive(from, "id"), &sender) ||
            !id(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(message, "chat"), "id"), &chat)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    char chat_id[32], sender_id[32];
    snprintf(chat_id, sizeof(chat_id), "%" PRId64, chat);
    snprintf(sender_id, sizeof(sender_id), "%" PRId64, sender);
    const claw_im_gateway_inbound_event_t event = {
        .source = "tg_gateway", .channel = "telegram", .chat_id = chat_id, .sender_id = sender_id,
        .event_type = CLAW_IM_APPROVAL_EVENT, .message_id = key, .text = data
    };
    esp_err_t err = claw_im_gateway_publish_inbound(h->gateway, &event);
    // A failed Telegram acknowledgement must never replay a decision.
    cJSON *ack = cJSON_CreateObject(), *result = NULL;
    if (!ack || !cJSON_AddStringToObject(ack, "callback_query_id", key) ||
            !cJSON_AddStringToObject(ack, "text", err == ESP_OK ? "已提交" : "请求已失效或你不是发起人") ||
            tg_request(h, "answerCallbackQuery", ack, NULL, &result) != ESP_OK) {
        ESP_LOGW(TAG, "Cannot acknowledge callback");
    }
    cJSON_Delete(ack);
    cJSON_Delete(result);
    return ESP_OK;
}

static esp_err_t poll_once(claw_im_tg_handle_t h)
{
    cJSON *body = cJSON_CreateObject(), *root = NULL;
    esp_err_t err = ESP_OK;
    const char *types[] = {"message", "callback_query"};
    cJSON *updates_filter = cJSON_CreateStringArray(types, 2);
    if (!body || !updates_filter || !cJSON_AddItemToObject(body, "allowed_updates", updates_filter)) {
        cJSON_Delete(updates_filter);
        err = ESP_ERR_NO_MEM;
    } else if (!cJSON_AddNumberToObject(body, "timeout", TG_POLL_SECONDS) ||
               !cJSON_AddNumberToObject(body, "limit", 16) ||
               (h->next_update_id && !cJSON_AddNumberToObject(body, "offset", (double)h->next_update_id))) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        err = tg_request(h, "getUpdates", body, NULL, &root);
    }
    cJSON_Delete(body);
    if (err != ESP_OK) {
        return err;
    }
    cJSON *updates = cJSON_GetObjectItemCaseSensitive(root, "result");
    if (!cJSON_IsArray(updates)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *item;
    cJSON_ArrayForEach(item, updates) {
        if (err != ESP_OK || atomic_load(&h->stop)) {
            break;
        }
        int64_t update;
        if (!id(cJSON_GetObjectItemCaseSensitive(item, "update_id"), &update) || update < 0 || update == TG_SAFE_ID) {
            err = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        if (update < h->next_update_id) {
            continue;
        }
        cJSON *message = cJSON_GetObjectItemCaseSensitive(item, "message");
        cJSON *callback = cJSON_GetObjectItemCaseSensitive(item, "callback_query");
        if (cJSON_IsObject(callback)) {
            err = handle_callback(h, callback);
        } else if (cJSON_IsObject(message)) {
            err = handle_message(h, message);
        }
        // Invalid/unsupported input is skipped; transient local admission failures retry this update.
        if (err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_INVALID_ARG || err == ESP_ERR_INVALID_SIZE) {
            ESP_LOGW(TAG, "Rejected malformed update %" PRId64, update);
            err = ESP_OK;
        }
        if (err != ESP_OK) {
            break;
        }
        h->next_update_id = update + 1;
    }
    cJSON_Delete(root);
    return err;
}

static bool remote_path_valid(const char *path)
{
    if (!path || !*path || path[0] == '/' || strlen(path) >= TG_REMOTE_PATH_BYTES || strstr(path, "..")) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '/' ||
                *p == '.' || *p == '_' || *p == '-')) {
            return false;
        }
    }
    return true;
}

static esp_err_t save_attachment(claw_im_tg_handle_t h, attachment_t *job)
{
    tg_control_t control;
    tg_control_init(&control, h, NULL, TG_REQUEST_MS);
    cJSON *body = cJSON_CreateObject(), *root = NULL;
    esp_err_t err = body && cJSON_AddStringToObject(body, "file_id", job->file_id) ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = tg_request(h, "getFile", body, &control.control, &root);
    }
    cJSON_Delete(body);
    if (err != ESP_OK) {
        return err;
    }
    const char *remote = string(cJSON_GetObjectItemCaseSensitive(root, "result"), "file_path");
    if (!remote_path_valid(remote)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    saved_t *saved = calloc(1, sizeof(*saved));
    if (!saved) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    claw_im_attachment_guess_extension(remote, job->filename, job->mime, saved->extension);
    err = claw_im_attachment_build_saved_paths(h->root, "telegram", job->chat, job->message, job->kind,
                                               saved->extension, saved->directory, sizeof(saved->directory),
                                               saved->name, sizeof(saved->name), saved->path, sizeof(saved->path));
    saved->url = claw_utils_string_dup_printf(TG_API_BASE "/file/bot%s/%s", h->token, remote);
    cJSON_Delete(root);
    if (!saved->url) {
        err = ESP_ERR_NO_MEM;
    }
    claw_im_attachment_download_result_t download = {0};
    if (err == ESP_OK) {
        err = claw_im_attachment_download(
        &(claw_im_attachment_download_config_t) {
            .url = saved->url, .path = saved->path, .max_bytes = h->max_file_bytes, .control = &control.control
        },
        &download);
    }
    if (err == ESP_OK) {
        const claw_im_attachment_payload_config_t payload = {.platform = "telegram",
                                                             .attachment_kind = job->kind,
                                                             .saved_path = saved->path,
                                                             .saved_dir = saved->directory,
                                                             .saved_name = saved->name,
                                                             .original_filename = job->filename,
                                                             .mime = job->mime,
                                                             .caption = job->caption,
                                                             .source_key = "platform_file_id",
                                                             .source_value = job->file_id,
                                                             .size_bytes = download.size_bytes,
                                                             .saved_at_ms = claw_utils_time_now_ms()
                                                            };
        err = claw_im_attachment_build_payload_json(&payload, &saved->payload);
    }
    if (err == ESP_OK) {
        const claw_im_gateway_inbound_event_t event = {.source = "tg_gateway",
                                                       .channel = "telegram",
                                                       .chat_id = job->chat,
                                                       .sender_id = job->sender,
                                                       .message_id = job->message,
                                                       .event_type = "attachment_saved",
                                                       .content_type = job->content_type,
                                                       .text = "",
                                                       .payload_json = saved->payload,
                                                       .timestamp_ms = claw_utils_time_now_ms()
                                                      };
        err = claw_im_gateway_publish_inbound(h->gateway, &event);
    }
    free(saved->url);
    free(saved->payload);
    free(saved);
    return err;
}

static bool await_start(claw_im_tg_handle_t h)
{
    while (!atomic_load(&h->stop) && !atomic_load(&h->started)) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return !atomic_load(&h->stop);
}

void tg_attachment_task(void *ctx)
{
    claw_im_tg_handle_t h = ctx;
    if (await_start(h)) {
        while (!atomic_load(&h->stop)) {
            attachment_t *job = NULL;
            if (xQueueReceive(h->attachments, &job, pdMS_TO_TICKS(100)) != pdTRUE) {
                continue;
            }
            esp_err_t err = atomic_load(&h->stop) ? CLAW_IM_ERR_CANCELLED : save_attachment(h, job);
            free_job(job);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Attachment processing failed: %s", esp_err_to_name(err));
            }
        }
    }
    atomic_store(&h->attachment_live, false);
    claw_task_delete(NULL);
}

void tg_poll_task(void *ctx)
{
    claw_im_tg_handle_t h = ctx;
    if (await_start(h)) {
        while (claw_im_gateway_wait_network(h->gateway, &h->stop)) {
            esp_err_t err = poll_once(h);
            if (err != ESP_OK && !atomic_load(&h->stop)) {
                ESP_LOGW(TAG, "Polling failed: %s", esp_err_to_name(err));
                for (unsigned i = 0; i < TG_RETRY_MS / 50 && !atomic_load(&h->stop); ++i) {
                    vTaskDelay(pdMS_TO_TICKS(50));
                }
            }
        }
    }
    atomic_store(&h->poll_live, false);
    claw_task_delete(NULL);
}
