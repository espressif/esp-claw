/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cap_im_feishu.h"
#include "claw_im_feishu_frame.h"
#include "claw_im_feishu_api.h"
#include "claw_utils_time.h"
#include <limits.h>
#include "claw_json.h"
#include "claw_utils_string.h"

#include <inttypes.h>
#include <errno.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "claw_im_attachment.h"
#include "claw_cap.h"
#include "claw_task.h"
#include "claw_im_gateway.h"
#include "esp_check.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_attr.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"


#define CAP_IM_FEISHU_APP_ID_LEN 64
#define CAP_IM_FEISHU_APP_SECRET_LEN 256
#define CAP_IM_FEISHU_URL_LEN 512
#define CAP_IM_FEISHU_PATH_LEN 256
#define CAP_IM_FEISHU_NAME_LEN 96
#define CAP_IM_FEISHU_MAX_RESPONSE 4096
#define CAP_IM_FEISHU_DEDUP_CACHE_SIZE 64
#define CAP_IM_FEISHU_RECONNECT_DELAY_MS 3000
#define CAP_IM_FEISHU_INITIAL_CONNECT_TIMEOUT_MS 15000
#define CAP_IM_FEISHU_ATTACHMENT_QUEUE_LEN 8

static claw_im_gateway_handle_t s_gateway; // Explicitly bound by application registration.
static bool cap_im_feishu_attachment_cancelled(void *ctx) { return atomic_load((atomic_bool *)ctx); }
static const char *TAG = "cap_im_feishu";

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} cap_im_feishu_resp_t;

typedef struct {
    char *chat_id;
    char *sender_id;
    char *message_id;
    char *attachment_kind;
    char *resource_key;
    char *original_filename;
    char *content_json;
    char *content_type;
} cap_im_feishu_attachment_job_t;

typedef struct {
    const char *chat_id;
    const char *message_id;
    const char *attachment_kind;
    const char *original_filename;
    char *saved_dir;
    size_t saved_dir_size;
    char *saved_name;
    size_t saved_name_size;
    char *saved_path;
    size_t saved_path_size;
} cap_im_feishu_attachment_path_t;

typedef struct {
    char app_id[CAP_IM_FEISHU_APP_ID_LEN];
    char app_secret[CAP_IM_FEISHU_APP_SECRET_LEN];
    claw_im_feishu_api_handle_t api;
    char ws_url[CAP_IM_FEISHU_URL_LEN];
    int ws_ping_interval_ms;
    int ws_reconnect_interval_ms;
    int ws_reconnect_nonce_ms;
    int ws_service_id;
    bool ws_connected;
    bool ws_ever_connected;
    int64_t ws_disconnect_since_ms;
    atomic_bool stop_requested;
    bool enable_inbound_attachments;
    size_t max_inbound_file_bytes;
    char attachment_root_dir[CAP_IM_FEISHU_PATH_LEN];
    esp_websocket_client_handle_t ws_client;
    TaskHandle_t ws_task;
    TaskHandle_t attachment_task;
    QueueHandle_t attachment_queue;
    uint64_t seen_message_keys[CAP_IM_FEISHU_DEDUP_CACHE_SIZE];
    size_t seen_message_idx;
} cap_im_feishu_state_t;

static EXT_RAM_BSS_ATTR cap_im_feishu_state_t s_feishu;
static bool s_feishu_initialized;

static void cap_im_feishu_init_defaults(void)
{
    if (s_feishu_initialized) {
        return;
    }

    s_feishu.ws_ping_interval_ms = 120000;
    s_feishu.ws_reconnect_interval_ms = 30000;
    s_feishu.ws_reconnect_nonce_ms = 30000;
    s_feishu_initialized = true;
}

static int64_t cap_im_feishu_now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static uint64_t cap_im_feishu_fnv1a64(const char *text)
{
    uint64_t hash = 1469598103934665603ULL;

    if (!text) {
        return hash;
    }

    while (*text) {
        hash ^= (uint8_t)(*text++);
        hash *= 1099511628211ULL;
    }

    return hash;
}

static bool cap_im_feishu_dedup_check_and_record(const char *message_id)
{
    uint64_t key = cap_im_feishu_fnv1a64(message_id);
    size_t i;

    for (i = 0; i < CAP_IM_FEISHU_DEDUP_CACHE_SIZE; i++) {
        if (s_feishu.seen_message_keys[i] == key) {
            return true;
        }
    }

    s_feishu.seen_message_keys[s_feishu.seen_message_idx] = key;
    s_feishu.seen_message_idx = (s_feishu.seen_message_idx + 1) % CAP_IM_FEISHU_DEDUP_CACHE_SIZE;
    return false;
}

static esp_err_t cap_im_feishu_resp_init(cap_im_feishu_resp_t *resp)
{
    if (!resp) {
        return ESP_ERR_INVALID_ARG;
    }

    resp->buf = calloc(1, CAP_IM_FEISHU_MAX_RESPONSE);
    if (!resp->buf) {
        return ESP_ERR_NO_MEM;
    }
    resp->cap = CAP_IM_FEISHU_MAX_RESPONSE;
    resp->len = 0;
    return ESP_OK;
}

static esp_err_t cap_im_feishu_resp_append(cap_im_feishu_resp_t *resp, const char *data, size_t len)
{
    char *grown = NULL;
    size_t cap = 0;

    if (!resp || !data) {
        return ESP_ERR_INVALID_ARG;
    }

    cap = resp->cap;
    while (resp->len + len + 1 > cap) {
        cap *= 2;
    }

    if (cap != resp->cap) {
        grown = realloc(resp->buf, cap);
        if (!grown) {
            return ESP_ERR_NO_MEM;
        }
        resp->buf = grown;
        resp->cap = cap;
    }

    memcpy(resp->buf + resp->len, data, len);
    resp->len += len;
    resp->buf[resp->len] = '\0';
    return ESP_OK;
}

static void cap_im_feishu_resp_free(cap_im_feishu_resp_t *resp)
{
    if (!resp) {
        return;
    }

    free(resp->buf);
    memset(resp, 0, sizeof(*resp));
}

static bool cap_im_feishu_parse_query_param(const char *url, const char *key, char *out, size_t out_size)
{
    const char *q = NULL;
    size_t key_len = 0;

    if (!url || !key || !out || out_size == 0) {
        return false;
    }

    q = strchr(url, '?');
    if (!q) {
        return false;
    }
    q++;
    key_len = strlen(key);

    while (*q) {
        const char *eq = strchr(q, '=');
        const char *amp = NULL;
        size_t name_len = 0;
        size_t value_len = 0;
        size_t copy_len = 0;

        if (!eq) {
            break;
        }
        amp = strchr(eq + 1, '&');
        name_len = (size_t)(eq - q);
        if (name_len == key_len && strncmp(q, key, key_len) == 0) {
            value_len = amp ? (size_t)(amp - (eq + 1)) : strlen(eq + 1);
            if (value_len >= out_size) return false;
            copy_len = value_len;
            memcpy(out, eq + 1, copy_len);
            out[copy_len] = '\0';
            return true;
        }
        if (!amp) {
            break;
        }
        q = amp + 1;
    }

    return false;
}

static esp_err_t cap_im_feishu_pull_ws_config(void)
{
    cJSON *root = NULL;
    esp_err_t err = claw_im_feishu_api_get_endpoint(s_feishu.api, NULL, &root);
    if (err != ESP_OK) return err;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *config = cJSON_GetObjectItemCaseSensitive(data, "ClientConfig");
    const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "URL"));
    char service[24];
    if (!url || strncmp(url, "wss://", 6) || strlen(url) >= sizeof(s_feishu.ws_url) ||
        !cap_im_feishu_parse_query_param(url, "service_id", service, sizeof(service))) err = ESP_ERR_INVALID_RESPONSE;
    if (err == ESP_OK) {
        char *end = NULL;
        errno = 0;
        long id = strtol(service, &end, 10);
        if (!service[0] || *end || errno || id < 0 || id > INT_MAX) err = ESP_ERR_INVALID_RESPONSE;
        else { strcpy(s_feishu.ws_url, url); s_feishu.ws_service_id = (int)id; }
    }
    cJSON *ping = cJSON_GetObjectItemCaseSensitive(config, "PingInterval");
    cJSON *retry = cJSON_GetObjectItemCaseSensitive(config, "ReconnectInterval");
    cJSON *nonce = cJSON_GetObjectItemCaseSensitive(config, "ReconnectNonce");
    if (cJSON_IsNumber(ping) && ping->valuedouble >= 1 && ping->valuedouble <= 300 && ping->valuedouble == ping->valueint)
        s_feishu.ws_ping_interval_ms = ping->valueint * 1000;
    if (cJSON_IsNumber(retry) && retry->valuedouble >= 1 && retry->valuedouble <= 300 && retry->valuedouble == retry->valueint)
        s_feishu.ws_reconnect_interval_ms = retry->valueint * 1000;
    if (cJSON_IsNumber(nonce) && nonce->valuedouble >= 0 && nonce->valuedouble <= 60 && nonce->valuedouble == nonce->valueint)
        s_feishu.ws_reconnect_nonce_ms = nonce->valueint * 1000;
    cJSON_Delete(root);
    return err;
}

static esp_err_t cap_im_feishu_publish_inbound_text(const char *chat_id,
                                                    const char *sender_id,
                                                    const char *message_id,
                                                    const char *content)
{
    if (!content || !content[0]) {
        return ESP_OK;
    }

    return claw_im_gateway_publish_inbound(s_gateway, &(claw_im_gateway_inbound_event_t) {
        .source_cap = "feishu_gateway",
        .channel = "feishu",
        .chat_id = chat_id,
        .sender_id = sender_id,
        .message_id = message_id,
        .event_type = "message",
        .content_type = "text",
        .text = content,
        .timestamp_ms = claw_utils_time_now_ms(),
    });
}

static esp_err_t cap_im_feishu_publish_attachment_event(const char *chat_id,
                                                        const char *sender_id,
                                                        const char *message_id,
                                                        const char *content_type,
                                                        const char *payload_json)
{
    if (!chat_id || !message_id || !content_type || !payload_json) {
        return ESP_ERR_INVALID_ARG;
    }

    return claw_im_gateway_publish_inbound(s_gateway, &(claw_im_gateway_inbound_event_t) {
        .source_cap = "feishu_gateway",
        .channel = "feishu",
        .chat_id = chat_id,
        .sender_id = sender_id,
        .message_id = message_id,
        .event_type = "attachment_saved",
        .content_type = content_type,
        .text = "",
        .payload_json = payload_json,
        .timestamp_ms = claw_utils_time_now_ms(),
    });
}

static char *cap_im_feishu_strdup_or_empty(const char *value)
{
    return strdup(value ? value : "");
}

static void cap_im_feishu_free_attachment_job(cap_im_feishu_attachment_job_t *job)
{
    if (!job) {
        return;
    }

    free(job->chat_id);
    free(job->sender_id);
    free(job->message_id);
    free(job->attachment_kind);
    free(job->resource_key);
    free(job->original_filename);
    free(job->content_json);
    free(job->content_type);
    free(job);
}

static cap_im_feishu_attachment_job_t *cap_im_feishu_make_attachment_job(const char *chat_id,
                                                                         const char *sender_id,
                                                                         const char *message_id,
                                                                         const char *attachment_kind,
                                                                         const char *resource_key,
                                                                         const char *original_filename,
                                                                         const char *content_json,
                                                                         const char *content_type)
{
    cap_im_feishu_attachment_job_t *job = calloc(1, sizeof(*job));

    if (!job) {
        return NULL;
    }

    job->chat_id = cap_im_feishu_strdup_or_empty(chat_id);
    job->sender_id = cap_im_feishu_strdup_or_empty(sender_id);
    job->message_id = cap_im_feishu_strdup_or_empty(message_id);
    job->attachment_kind = cap_im_feishu_strdup_or_empty(attachment_kind);
    job->resource_key = cap_im_feishu_strdup_or_empty(resource_key);
    job->original_filename = cap_im_feishu_strdup_or_empty(original_filename);
    job->content_json = cap_im_feishu_strdup_or_empty(content_json);
    job->content_type = cap_im_feishu_strdup_or_empty(content_type);
    if (!job->chat_id || !job->sender_id || !job->message_id || !job->attachment_kind ||
            !job->resource_key || !job->original_filename || !job->content_json || !job->content_type) {
        cap_im_feishu_free_attachment_job(job);
        return NULL;
    }

    return job;
}

static esp_err_t cap_im_feishu_save_attachment_metadata(const char *chat_id,
                                                        const char *sender_id,
                                                        const char *message_id,
                                                        const char *message_type,
                                                        const char *content_json)
{
    char saved_dir[CAP_IM_FEISHU_PATH_LEN];
    char saved_name[CAP_IM_FEISHU_NAME_LEN];
    char saved_path[CAP_IM_FEISHU_PATH_LEN];
    char *payload_json = NULL;
    esp_err_t err;

    if (!s_feishu.enable_inbound_attachments || !s_feishu.attachment_root_dir[0] ||
            !chat_id || !message_id || !message_type || !content_json) {
        return ESP_ERR_INVALID_STATE;
    }

    err = claw_im_attachment_build_saved_paths(s_feishu.attachment_root_dir,
                                              "feishu",
                                              chat_id,
                                              message_id,
                                              message_type,
                                              ".json",
                                              saved_dir,
                                              sizeof(saved_dir),
                                              saved_name,
                                              sizeof(saved_name),
                                              saved_path,
                                              sizeof(saved_path));
    if (err != ESP_OK) {
        return err;
    }

    err = claw_im_attachment_save_buffer_to_file(saved_path,
        (const unsigned char *)content_json,
        strlen(content_json),
        &(claw_im_gateway_control_t){.stop_requested = cap_im_feishu_attachment_cancelled, .ctx = &s_feishu.stop_requested});
    if (err != ESP_OK) {
        return err;
    }

    err = claw_im_attachment_build_payload_json(
    &(claw_im_attachment_payload_config_t) {
        .platform = "feishu",
        .attachment_kind = message_type,
        .saved_path = saved_path,
        .saved_dir = saved_dir,
        .saved_name = saved_name,
        .original_filename = NULL,
        .mime = "application/json",
        .caption = NULL,
        .source_key = "message_type",
        .source_value = message_type,
        .size_bytes = strlen(content_json),
        .saved_at_ms = claw_utils_time_now_ms(),
    }, &payload_json);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Feishu metadata payload build failed message=%s path=%s", message_id, saved_path);
        return err;
    }

    err = cap_im_feishu_publish_attachment_event(chat_id,
                                                 sender_id,
                                                 message_id,
                                                 message_type,
                                                 payload_json);
    free(payload_json);
    return err;
}

static esp_err_t cap_im_feishu_extract_attachment_fields(const char *message_type,
                                                         const char *content_json,
                                                         char **out_resource_key,
                                                         char **out_original_filename)
{
    cJSON *root = NULL;
    cJSON *resource_json = NULL;
    cJSON *name_json = NULL;

    if (out_resource_key) {
        *out_resource_key = NULL;
    }
    if (out_original_filename) {
        *out_original_filename = NULL;
    }
    if (!message_type || !content_json || !out_resource_key || !out_original_filename) {
        return ESP_ERR_INVALID_ARG;
    }

    root = cJSON_Parse(content_json);
    if (!root) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    if (strcmp(message_type, "image") == 0) {
        resource_json = cJSON_GetObjectItem(root, "image_key");
        name_json = cJSON_GetObjectItem(root, "file_name");
    } else if (strcmp(message_type, "file") == 0) {
        resource_json = cJSON_GetObjectItem(root, "file_key");
        name_json = cJSON_GetObjectItem(root, "file_name");
    }

    if (!cJSON_IsString(resource_json) || !resource_json->valuestring || !resource_json->valuestring[0]) {
        cJSON_Delete(root);
        return ESP_ERR_NOT_FOUND;
    }

    *out_resource_key = strdup(resource_json->valuestring);
    if (cJSON_IsString(name_json) && name_json->valuestring && name_json->valuestring[0]) {
        *out_original_filename = strdup(name_json->valuestring);
    } else {
        *out_original_filename = strdup("");
    }
    cJSON_Delete(root);
    if (!*out_resource_key || !*out_original_filename) {
        free(*out_resource_key);
        free(*out_original_filename);
        *out_resource_key = NULL;
        *out_original_filename = NULL;
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

static esp_err_t cap_im_feishu_build_attachment_path(cap_im_feishu_attachment_path_t *path, const char *mime)
{
    if (!path) return ESP_ERR_INVALID_ARG;
    char extension[CLAW_IM_ATTACHMENT_EXT_BYTES];
    claw_im_attachment_guess_extension(NULL, path->original_filename, mime, extension);
    return claw_im_attachment_build_saved_paths(s_feishu.attachment_root_dir, "feishu", path->chat_id,
        path->message_id, path->attachment_kind, extension, path->saved_dir, path->saved_dir_size,
        path->saved_name, path->saved_name_size, path->saved_path, path->saved_path_size);
}

static esp_err_t cap_im_feishu_download_attachment(const char *message_id, const char *resource_key,
                                                   const char *kind, cap_im_feishu_attachment_path_t *path,
                                                   char *mime, size_t mime_size, size_t *out_bytes)
{
    if (!path || !mime || mime_size < CLAW_IM_ATTACHMENT_MIME_BYTES || !out_bytes) return ESP_ERR_INVALID_ARG;
    mime[0] = 0; *out_bytes = 0;
    // Include the resource key so multiple files in one post cannot overwrite each other.
    char *file_key = claw_utils_string_dup_printf("%s:%s", message_id, resource_key);
    if (!file_key) return ESP_ERR_NO_MEM;
    cap_im_feishu_attachment_path_t destination = *path;
    destination.message_id = file_key;
    // A distinct staging name avoids replacing a published final path before MIME is known.
    esp_err_t err = claw_im_attachment_build_saved_paths(s_feishu.attachment_root_dir, "feishu", path->chat_id,
        file_key, "transfer", ".bin", path->saved_dir, path->saved_dir_size, path->saved_name,
        path->saved_name_size, path->saved_path, path->saved_path_size);
    char *staging = err == ESP_OK ? strdup(path->saved_path) : NULL;
    if (err == ESP_OK && !staging) err = ESP_ERR_NO_MEM;
    claw_im_attachment_download_result_t result;
    if (err == ESP_OK) err = claw_im_feishu_api_download(s_feishu.api, &(claw_im_feishu_resource_config_t){
        .message_id = message_id, .resource_key = resource_key, .kind = kind, .path = staging,
        .max_bytes = s_feishu.max_inbound_file_bytes}, &result);
    bool owns_staging = err == ESP_OK;
    if (err == ESP_OK) err = cap_im_feishu_build_attachment_path(&destination, result.mime);
    if (err == ESP_OK && atomic_load(&s_feishu.stop_requested)) err = CLAW_IM_ERR_CANCELLED;
    if (err == ESP_OK && rename(staging, path->saved_path)) err = ESP_FAIL;
    if (err == ESP_OK) { strcpy(mime, result.mime); *out_bytes = result.size_bytes; }
    else if (owns_staging) remove(staging);
    free(staging); free(file_key);
    return err;
}

static esp_err_t cap_im_feishu_save_attachment(const char *chat_id,
                                               const char *sender_id,
                                               const char *message_id,
                                               const char *attachment_kind,
                                               const char *resource_key,
                                               const char *original_filename,
                                               const char *content_json,
                                               const char *content_type)
{
    char saved_dir[CAP_IM_FEISHU_PATH_LEN];
    char saved_name[CAP_IM_FEISHU_NAME_LEN];
    char saved_path[CAP_IM_FEISHU_PATH_LEN];
    cap_im_feishu_attachment_path_t path = {
        .chat_id = chat_id,
        .message_id = message_id,
        .attachment_kind = attachment_kind,
        .original_filename = original_filename,
        .saved_dir = saved_dir,
        .saved_dir_size = sizeof(saved_dir),
        .saved_name = saved_name,
        .saved_name_size = sizeof(saved_name),
        .saved_path = saved_path,
        .saved_path_size = sizeof(saved_path),
    };
    char mime[CLAW_IM_ATTACHMENT_MIME_BYTES] = {0};
    char *payload_json = NULL;
    size_t bytes = 0;
    esp_err_t err;

    if (!chat_id || !message_id || !attachment_kind || !resource_key || !content_type) {
        return ESP_ERR_INVALID_ARG;
    }

    err = cap_im_feishu_download_attachment(message_id,
                                            resource_key,
                                            attachment_kind,
                                            &path,
                                            mime,
                                            sizeof(mime),
                                            &bytes);
    if (err != ESP_OK) {
        ESP_LOGW(TAG,
                 "Feishu attachment download failed message=%s kind=%s err=%s, fallback to metadata",
                 message_id,
                 attachment_kind,
                 esp_err_to_name(err));
        return cap_im_feishu_save_attachment_metadata(chat_id,
                                                      sender_id,
                                                      message_id,
                                                      attachment_kind,
                                                      content_json);
    }

    err = claw_im_attachment_build_payload_json(
    &(claw_im_attachment_payload_config_t) {
        .platform = "feishu",
        .attachment_kind = attachment_kind,
        .saved_path = saved_path,
        .saved_dir = saved_dir,
        .saved_name = saved_name,
        .original_filename = original_filename,
        .mime = mime[0] ? mime : NULL,
        .caption = NULL,
        .source_key = "resource_key",
        .source_value = resource_key,
        .size_bytes = bytes,
        .saved_at_ms = claw_utils_time_now_ms(),
    }, &payload_json);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Feishu attachment payload build failed message=%s path=%s", message_id, saved_path);
        return err;
    }

    err = cap_im_feishu_publish_attachment_event(chat_id,
                                                 sender_id,
                                                 message_id,
                                                 content_type,
                                                 payload_json);
    free(payload_json);
    return err;
}

static void cap_im_feishu_attachment_task(void *arg)
{
    cap_im_feishu_attachment_job_t *job = NULL;

    (void)arg;

    while (1) {
        if (xQueueReceive(s_feishu.attachment_queue, &job, pdMS_TO_TICKS(200)) == pdTRUE) {
            if (job) {
                esp_err_t err = cap_im_feishu_save_attachment(job->chat_id,
                                                              job->sender_id,
                                                              job->message_id,
                                                              job->attachment_kind,
                                                              job->resource_key,
                                                              job->original_filename,
                                                              job->content_json,
                                                              job->content_type);

                if (err != ESP_OK) {
                    ESP_LOGW(TAG,
                             "Feishu attachment save failed message=%s kind=%s err=%s",
                             job->message_id,
                             job->attachment_kind,
                             esp_err_to_name(err));
                }
                cap_im_feishu_free_attachment_job(job);
            }
            continue;
        }

        if (s_feishu.stop_requested) {
            break;
        }
    }

    s_feishu.attachment_task = NULL;
    claw_task_delete(NULL);
}

static void cap_im_feishu_queue_attachment(const char *chat_id,
                                           const char *sender_id,
                                           const char *message_id,
                                           const char *attachment_kind,
                                           const char *content_json)
{
    char *resource_key = NULL;
    char *original_filename = NULL;
    cap_im_feishu_attachment_job_t *job = NULL;
    esp_err_t err;

    if (!s_feishu.enable_inbound_attachments || !s_feishu.attachment_queue || !content_json || !content_json[0]) {
        return;
    }

    err = cap_im_feishu_extract_attachment_fields(attachment_kind,
                                                  content_json,
                                                  &resource_key,
                                                  &original_filename);
    if (err != ESP_OK) {
        ESP_LOGW(TAG,
                 "Feishu attachment parse failed message=%s kind=%s err=%s",
                 message_id,
                 attachment_kind,
                 esp_err_to_name(err));
        return;
    }

    job = cap_im_feishu_make_attachment_job(chat_id,
                                            sender_id,
                                            message_id,
                                            attachment_kind,
                                            resource_key,
                                            original_filename,
                                            content_json,
                                            attachment_kind);
    free(resource_key);
    free(original_filename);
    if (!job) {
        ESP_LOGW(TAG, "Feishu attachment alloc failed message=%s", message_id);
        return;
    }

    if (xQueueSend(s_feishu.attachment_queue, &job, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Feishu attachment queue full message=%s kind=%s", message_id, attachment_kind);
        cap_im_feishu_free_attachment_job(job);
    }
}

static char *cap_im_feishu_build_attachment_content_json(const char *attachment_kind,
                                                         const char *resource_key,
                                                         const char *original_filename)
{
    cJSON *root = NULL;
    char *json = NULL;

    if (!attachment_kind || !resource_key || !resource_key[0]) {
        return NULL;
    }

    root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }

    if (strcmp(attachment_kind, "image") == 0) {
        cJSON_AddStringToObject(root, "image_key", resource_key);
        if (original_filename && original_filename[0]) {
            cJSON_AddStringToObject(root, "file_name", original_filename);
        }
    } else {
        cJSON_AddStringToObject(root, "file_key", resource_key);
        if (original_filename && original_filename[0]) {
            cJSON_AddStringToObject(root, "file_name", original_filename);
        }
    }

    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

static void cap_im_feishu_queue_post_attachment(const char *chat_id,
                                                const char *sender_id,
                                                const char *message_id,
                                                const char *attachment_kind,
                                                const char *resource_key,
                                                const char *original_filename)
{
    char *content_json = NULL;

    if (!resource_key || !resource_key[0]) {
        return;
    }

    content_json = cap_im_feishu_build_attachment_content_json(attachment_kind,
                                                               resource_key,
                                                               original_filename);
    if (!content_json) {
        ESP_LOGW(TAG, "Feishu post attachment json build failed message=%s", message_id);
        return;
    }
    cap_im_feishu_queue_attachment(chat_id,
                                   sender_id,
                                   message_id,
                                   attachment_kind,
                                   content_json);
    free(content_json);
}

static char *cap_im_feishu_extract_text(const char *content_json)
{
    cJSON *root = NULL;
    cJSON *text_json = NULL;
    char *copy = NULL;

    if (!content_json || !content_json[0]) {
        return NULL;
    }

    root = cJSON_Parse(content_json);
    if (!root) {
        return NULL;
    }
    text_json = cJSON_GetObjectItem(root, "text");
    if (cJSON_IsString(text_json) && text_json->valuestring && text_json->valuestring[0]) {
        copy = strdup(text_json->valuestring);
    }
    cJSON_Delete(root);
    return copy;
}

static bool cap_im_feishu_post_has_style(cJSON *style, const char *name)
{
    cJSON *item = NULL;

    if (!cJSON_IsArray(style) || !name) {
        return false;
    }

    cJSON_ArrayForEach(item, style) {
        if (cJSON_IsString(item) && item->valuestring && strcmp(item->valuestring, name) == 0) {
            return true;
        }
    }

    return false;
}

static cJSON *cap_im_feishu_post_select_body(cJSON *root)
{
    static const char *locale_keys[] = {"zh_cn", "en_us", "ja_jp"};
    size_t i = 0;
    cJSON *body = NULL;
    cJSON *content = NULL;

    if (!cJSON_IsObject(root)) {
        return NULL;
    }

    content = cJSON_GetObjectItem(root, "content");
    if (cJSON_IsArray(content)) {
        return root;
    }

    for (i = 0; i < sizeof(locale_keys) / sizeof(locale_keys[0]); i++) {
        body = cJSON_GetObjectItem(root, locale_keys[i]);
        content = cJSON_IsObject(body) ? cJSON_GetObjectItem(body, "content") : NULL;
        if (cJSON_IsArray(content)) {
            return body;
        }
    }

    cJSON_ArrayForEach(body, root) {
        content = cJSON_IsObject(body) ? cJSON_GetObjectItem(body, "content") : NULL;
        if (cJSON_IsArray(content)) {
            return body;
        }
    }

    return NULL;
}

static esp_err_t cap_im_feishu_post_append_styled_text(cap_im_feishu_resp_t *markdown,
                                                       const char *text,
                                                       cJSON *style)
{
    bool bold = cap_im_feishu_post_has_style(style, "bold");
    bool italic = cap_im_feishu_post_has_style(style, "italic");
    bool underline = cap_im_feishu_post_has_style(style, "underline");
    bool line_through = cap_im_feishu_post_has_style(style, "lineThrough");
    bool code_inline = cap_im_feishu_post_has_style(style, "codeInline");
    esp_err_t err;

    if (!text) {
        return ESP_OK;
    }

    if (bold && (err = cap_im_feishu_resp_append(markdown, "**", 2)) != ESP_OK) {
        return err;
    }
    if (italic && (err = cap_im_feishu_resp_append(markdown, "*", 1)) != ESP_OK) {
        return err;
    }
    if (underline && (err = cap_im_feishu_resp_append(markdown, "<u>", 3)) != ESP_OK) {
        return err;
    }
    if (line_through && (err = cap_im_feishu_resp_append(markdown, "~~", 2)) != ESP_OK) {
        return err;
    }
    if (code_inline && (err = cap_im_feishu_resp_append(markdown, "`", 1)) != ESP_OK) {
        return err;
    }

    err = cap_im_feishu_resp_append(markdown, text, strlen(text));
    if (err != ESP_OK) {
        return err;
    }

    if (code_inline && (err = cap_im_feishu_resp_append(markdown, "`", 1)) != ESP_OK) {
        return err;
    }
    if (line_through && (err = cap_im_feishu_resp_append(markdown, "~~", 2)) != ESP_OK) {
        return err;
    }
    if (underline && (err = cap_im_feishu_resp_append(markdown, "</u>", 4)) != ESP_OK) {
        return err;
    }
    if (italic && (err = cap_im_feishu_resp_append(markdown, "*", 1)) != ESP_OK) {
        return err;
    }
    if (bold && (err = cap_im_feishu_resp_append(markdown, "**", 2)) != ESP_OK) {
        return err;
    }

    return ESP_OK;
}

static esp_err_t cap_im_feishu_post_append_element(cap_im_feishu_resp_t *markdown,
                                                   cJSON *element,
                                                   const char *chat_id,
                                                   const char *sender_id,
                                                   const char *message_id)
{
    cJSON *tag_json = NULL;
    cJSON *text_json = NULL;
    cJSON *href_json = NULL;
    cJSON *style_json = NULL;
    cJSON *language_json = NULL;
    cJSON *image_key_json = NULL;
    cJSON *file_key_json = NULL;
    cJSON *name_json = NULL;
    cJSON *user_id_json = NULL;
    const char *tag = NULL;
    const char *text = NULL;
    const char *href = NULL;
    const char *key = NULL;
    esp_err_t err;

    if (!cJSON_IsObject(element)) {
        return ESP_OK;
    }

    tag_json = cJSON_GetObjectItem(element, "tag");
    tag = cJSON_IsString(tag_json) ? tag_json->valuestring : NULL;
    if (!tag) {
        return ESP_OK;
    }

    text_json = cJSON_GetObjectItem(element, "text");
    text = cJSON_IsString(text_json) && text_json->valuestring ? text_json->valuestring : "";
    style_json = cJSON_GetObjectItem(element, "style");

    if (strcmp(tag, "text") == 0) {
        return cap_im_feishu_post_append_styled_text(markdown, text, style_json);
    }

    if (strcmp(tag, "a") == 0) {
        href_json = cJSON_GetObjectItem(element, "href");
        href = cJSON_IsString(href_json) ? href_json->valuestring : NULL;
        if (!href || !href[0]) {
            return cap_im_feishu_post_append_styled_text(markdown, text, style_json);
        }
        if ((err = cap_im_feishu_resp_append(markdown, "[", 1)) != ESP_OK ||
                (err = cap_im_feishu_post_append_styled_text(markdown, text, style_json)) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, "](", 2)) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, href, strlen(href))) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, ")", 1)) != ESP_OK) {
            return err;
        }
        return ESP_OK;
    }

    if (strcmp(tag, "at") == 0) {
        user_id_json = cJSON_GetObjectItem(element, "user_id");
        name_json = cJSON_GetObjectItem(element, "user_name");
        if (cJSON_IsString(user_id_json) && user_id_json->valuestring &&
                strcmp(user_id_json->valuestring, "all") == 0) {
            return cap_im_feishu_resp_append(markdown, "@all", 4);
        }
        if (cJSON_IsString(name_json) && name_json->valuestring && name_json->valuestring[0]) {
            if ((err = cap_im_feishu_resp_append(markdown, "@", 1)) != ESP_OK) {
                return err;
            }
            return cap_im_feishu_resp_append(markdown, name_json->valuestring, strlen(name_json->valuestring));
        }
        if (cJSON_IsString(user_id_json) && user_id_json->valuestring && user_id_json->valuestring[0]) {
            if ((err = cap_im_feishu_resp_append(markdown, "@", 1)) != ESP_OK) {
                return err;
            }
            return cap_im_feishu_resp_append(markdown, user_id_json->valuestring, strlen(user_id_json->valuestring));
        }
        return cap_im_feishu_resp_append(markdown, "@unknown", 8);
    }

    if (strcmp(tag, "img") == 0) {
        char image_filename[CAP_IM_FEISHU_NAME_LEN];
        image_key_json = cJSON_GetObjectItem(element, "image_key");
        key = cJSON_IsString(image_key_json) ? image_key_json->valuestring : NULL;
        if (!key || !key[0]) {
            return ESP_OK;
        }
        snprintf(image_filename,
                 sizeof(image_filename),
                 "image_%08" PRIx32,
                 (uint32_t)cap_im_feishu_fnv1a64(key));
        cap_im_feishu_queue_post_attachment(chat_id, sender_id, message_id, "image", key, image_filename);
        if ((err = cap_im_feishu_resp_append(markdown,
                                             "![image](feishu:image:",
                                             sizeof("![image](feishu:image:") - 1)) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, key, strlen(key))) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, ")", 1)) != ESP_OK) {
            return err;
        }
        return ESP_OK;
    }

    if (strcmp(tag, "media") == 0 || strcmp(tag, "file") == 0) {
        file_key_json = cJSON_GetObjectItem(element, "file_key");
        key = cJSON_IsString(file_key_json) ? file_key_json->valuestring : NULL;
        name_json = cJSON_GetObjectItem(element, "file_name");
        text = cJSON_IsString(name_json) && name_json->valuestring && name_json->valuestring[0] ?
               name_json->valuestring : "file";
        if (!key || !key[0]) {
            return cap_im_feishu_resp_append(markdown, text, strlen(text));
        }
        cap_im_feishu_queue_post_attachment(chat_id, sender_id, message_id, "file", key, text);
        if ((err = cap_im_feishu_resp_append(markdown, "[", 1)) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, text, strlen(text))) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown,
                                                 "](feishu:file:",
                                                 sizeof("](feishu:file:") - 1)) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, key, strlen(key))) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, ")", 1)) != ESP_OK) {
            return err;
        }
        return ESP_OK;
    }

    if (strcmp(tag, "code_block") == 0) {
        language_json = cJSON_GetObjectItem(element, "language");
        if ((err = cap_im_feishu_resp_append(markdown, "\n```", 4)) != ESP_OK) {
            return err;
        }
        if (cJSON_IsString(language_json) && language_json->valuestring && language_json->valuestring[0] &&
                (err = cap_im_feishu_resp_append(markdown,
                                                 language_json->valuestring,
                                                 strlen(language_json->valuestring))) != ESP_OK) {
            return err;
        }
        if ((err = cap_im_feishu_resp_append(markdown, "\n", 1)) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, text, strlen(text))) != ESP_OK ||
                (err = cap_im_feishu_resp_append(markdown, "\n```\n", 5)) != ESP_OK) {
            return err;
        }
        return ESP_OK;
    }

    if (strcmp(tag, "hr") == 0) {
        return cap_im_feishu_resp_append(markdown, "\n---\n", 5);
    }

    return cap_im_feishu_resp_append(markdown, text, strlen(text));
}

static char *cap_im_feishu_extract_post_markdown(const char *content_json,
                                                 const char *chat_id,
                                                 const char *sender_id,
                                                 const char *message_id)
{
    cJSON *root = NULL;
    cJSON *body = NULL;
    cJSON *title_json = NULL;
    cJSON *content_json_array = NULL;
    cJSON *paragraph = NULL;
    cJSON *element = NULL;
    cap_im_feishu_resp_t markdown = {0};
    char *result = NULL;
    esp_err_t err;

    if (!content_json || !content_json[0]) {
        return NULL;
    }

    root = cJSON_Parse(content_json);
    if (!root) {
        return NULL;
    }

    body = cap_im_feishu_post_select_body(root);
    content_json_array = cJSON_IsObject(body) ? cJSON_GetObjectItem(body, "content") : NULL;
    if (!cJSON_IsArray(content_json_array)) {
        cJSON_Delete(root);
        return NULL;
    }

    err = cap_im_feishu_resp_init(&markdown);
    if (err != ESP_OK) {
        cJSON_Delete(root);
        return NULL;
    }

    title_json = cJSON_GetObjectItem(body, "title");
    if (cJSON_IsString(title_json) && title_json->valuestring && title_json->valuestring[0]) {
        err = cap_im_feishu_resp_append(&markdown, "**", 2);
        if (err == ESP_OK) {
            err = cap_im_feishu_resp_append(&markdown, title_json->valuestring, strlen(title_json->valuestring));
        }
        if (err == ESP_OK) {
            err = cap_im_feishu_resp_append(&markdown, "**\n\n", 4);
        }
        if (err != ESP_OK) {
            cap_im_feishu_resp_free(&markdown);
            cJSON_Delete(root);
            return NULL;
        }
    }

    cJSON_ArrayForEach(paragraph, content_json_array) {
        if (!cJSON_IsArray(paragraph)) {
            continue;
        }

        cJSON_ArrayForEach(element, paragraph) {
            err = cap_im_feishu_post_append_element(&markdown, element, chat_id, sender_id, message_id);
            if (err != ESP_OK) {
                cap_im_feishu_resp_free(&markdown);
                cJSON_Delete(root);
                return NULL;
            }
        }

        err = cap_im_feishu_resp_append(&markdown, "\n", 1);
        if (err != ESP_OK) {
            cap_im_feishu_resp_free(&markdown);
            cJSON_Delete(root);
            return NULL;
        }
    }

    while (markdown.len > 0 &&
            (markdown.buf[markdown.len - 1] == '\n' || markdown.buf[markdown.len - 1] == '\r' ||
             markdown.buf[markdown.len - 1] == ' ' || markdown.buf[markdown.len - 1] == '\t')) {
        markdown.len--;
        markdown.buf[markdown.len] = '\0';
    }

    if (markdown.len > 0) {
        result = markdown.buf;
        markdown.buf = NULL;
    }

    cap_im_feishu_resp_free(&markdown);
    cJSON_Delete(root);
    return result;
}

static void cap_im_feishu_handle_message_event(cJSON *event)
{
    cJSON *message = NULL;
    cJSON *sender = NULL;
    cJSON *sender_id_json = NULL;
    cJSON *open_id_json = NULL;
    cJSON *message_id_json = NULL;
    cJSON *chat_id_json = NULL;
    cJSON *chat_type_json = NULL;
    cJSON *message_type_json = NULL;
    cJSON *content_json = NULL;
    const char *message_id = NULL;
    const char *chat_id = NULL;
    const char *chat_type = "p2p";
    const char *message_type = "text";
    const char *sender_id = "";
    const char *route_id = NULL;

    if (!event) {
        return;
    }

    message = cJSON_GetObjectItem(event, "message");
    if (!cJSON_IsObject(message)) {
        return;
    }

    sender = cJSON_GetObjectItem(event, "sender");
    sender_id_json = cJSON_IsObject(sender) ? cJSON_GetObjectItem(sender, "sender_id") : NULL;
    open_id_json = cJSON_IsObject(sender_id_json) ? cJSON_GetObjectItem(sender_id_json, "open_id") : NULL;
    message_id_json = cJSON_GetObjectItem(message, "message_id");
    chat_id_json = cJSON_GetObjectItem(message, "chat_id");
    chat_type_json = cJSON_GetObjectItem(message, "chat_type");
    message_type_json = cJSON_GetObjectItem(message, "message_type");
    content_json = cJSON_GetObjectItem(message, "content");

    if (!cJSON_IsString(chat_id_json) || !chat_id_json->valuestring ||
            !cJSON_IsString(content_json) || !content_json->valuestring) {
        return;
    }

    message_id = cJSON_IsString(message_id_json) ? message_id_json->valuestring : "";
    chat_id = chat_id_json->valuestring;
    if (cJSON_IsString(chat_type_json) && chat_type_json->valuestring) {
        chat_type = chat_type_json->valuestring;
    }
    if (cJSON_IsString(message_type_json) && message_type_json->valuestring) {
        message_type = message_type_json->valuestring;
    }
    if (cJSON_IsString(open_id_json) && open_id_json->valuestring) {
        sender_id = open_id_json->valuestring;
    }

    if (message_id[0] && cap_im_feishu_dedup_check_and_record(message_id)) {
        ESP_LOGD(TAG, "Skip duplicate Feishu message %s", message_id);
        return;
    }

    route_id = chat_id;
    if (strcmp(chat_type, "p2p") == 0 && sender_id[0]) {
        route_id = sender_id;
    }

    if (strcmp(message_type, "text") == 0) {
        char *text = cap_im_feishu_extract_text(content_json->valuestring);
        char *clean = NULL;
        esp_err_t err;

        if (!text) {
            ESP_LOGW(TAG, "Feishu text content parse failed message=%s", message_id);
            return;
        }

        clean = text;
        if (strncmp(clean, "@_user_1 ", 9) == 0) {
            clean += 9;
        }
        while (*clean == ' ' || *clean == '\n') {
            clean++;
        }
        if (!clean[0]) {
            free(text);
            return;
        }

        err = cap_im_feishu_publish_inbound_text(route_id, sender_id, message_id, clean);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Feishu inbound publish failed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "Feishu text inbound chat=%s route=%s message=%s", chat_id, route_id, message_id);
        }
        free(text);
        return;
    }

    if (strcmp(message_type, "post") == 0) {
        char *markdown = cap_im_feishu_extract_post_markdown(content_json->valuestring,
                                                             route_id,
                                                             sender_id,
                                                             message_id);
        char *clean = NULL;
        esp_err_t err;

        if (!markdown) {
            ESP_LOGW(TAG, "Feishu post content parse failed message=%s", message_id);
            return;
        }

        clean = markdown;
        if (strncmp(clean, "@_user_1 ", 9) == 0) {
            clean += 9;
        }
        while (*clean == ' ' || *clean == '\n') {
            clean++;
        }
        if (!clean[0]) {
            free(markdown);
            return;
        }

        err = cap_im_feishu_publish_inbound_text(route_id, sender_id, message_id, clean);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Feishu post inbound publish failed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "Feishu post inbound chat=%s route=%s message=%s", chat_id, route_id, message_id);
        }
        free(markdown);
        return;
    }

    if (strcmp(message_type, "image") == 0 || strcmp(message_type, "file") == 0) {
        cap_im_feishu_queue_attachment(route_id,
                                       sender_id,
                                       message_id,
                                       message_type,
                                       content_json->valuestring);
        return;
    }

    ESP_LOGI(TAG, "Ignore Feishu message_type=%s message=%s", message_type, message_id);
}

static void cap_im_feishu_process_ws_event_json(const char *json, size_t len)
{
    cJSON *root = NULL;
    cJSON *event = NULL;
    cJSON *header = NULL;
    cJSON *event_type = NULL;

    if (!json || len == 0) {
        return;
    }

    root = cJSON_ParseWithLength(json, len);
    if (!root) {
        ESP_LOGW(TAG, "Feishu WS JSON parse failed");
        return;
    }

    event = cJSON_GetObjectItem(root, "event");
    header = cJSON_GetObjectItem(root, "header");
    event_type = cJSON_IsObject(header) ? cJSON_GetObjectItem(header, "event_type") : NULL;
    if (cJSON_IsObject(event) &&
            (!event_type || (cJSON_IsString(event_type) &&
                             strcmp(event_type->valuestring, "im.message.receive_v1") == 0))) {
        cap_im_feishu_handle_message_event(event);
    }

    cJSON_Delete(root);
}

static void cap_im_feishu_handle_ws_frame(const uint8_t *buf, size_t len)
{
    claw_im_feishu_frame_handle_t frame = NULL;
    claw_im_feishu_frame_info_t info;
    char type[32];
    if (claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t){.data = buf, .length = len}, &frame) != ESP_OK) {
        ESP_LOGW(TAG, "Invalid Feishu protobuf frame");
        return;
    }
    esp_err_t err = claw_im_feishu_frame_get_info(frame, &info);
    if (err != ESP_OK || claw_im_feishu_frame_get_header(frame, "type", type, sizeof(type)) != ESP_OK)
        goto done;
    if (info.method == 0 && strcmp(type, "pong") == 0 && info.payload_length) {
        cJSON *cfg = claw_json_parse_bounded((const char *)info.payload, info.payload_length, CLAW_IM_FEISHU_FRAME_BYTES);
        cJSON *ping = cJSON_GetObjectItemCaseSensitive(cfg, "PingInterval");
        if (cJSON_IsNumber(ping) && ping->valuedouble >= 1 && ping->valuedouble <= 300 &&
            ping->valuedouble == ping->valueint)
            s_feishu.ws_ping_interval_ms = ping->valueint * 1000;
        cJSON_Delete(cfg);
    } else if (info.method == 1 && strcmp(type, "event") == 0 && info.payload_length) {
        cap_im_feishu_process_ws_event_json((const char *)info.payload, info.payload_length);
        static const uint8_t ack[] = "{\"code\":200}";
        uint8_t *encoded = NULL;
        size_t length = 0;
        err = claw_im_feishu_frame_encode_response(frame, ack, sizeof(ack) - 1, &encoded, &length);
        if (err == ESP_OK && s_feishu.ws_client) {
            if (esp_websocket_client_send_bin(s_feishu.ws_client, (const char *)encoded, length, pdMS_TO_TICKS(1000)) != (int)length)
                ESP_LOGW(TAG, "Feishu frame acknowledgement failed");
        }
        free(encoded);
    }
done:
    claw_im_feishu_frame_delete(frame);
}

static void cap_im_feishu_ws_event_handler(void *arg,
                                           esp_event_base_t base,
                                           int32_t event_id,
                                           void *event_data)
{
    static uint8_t *rx_buf = NULL;
    static size_t rx_cap = 0;
    static size_t rx_length = 0;
    esp_websocket_event_data_t *event = (esp_websocket_event_data_t *)event_data;

    (void)arg;
    (void)base;

    if (event_id == WEBSOCKET_EVENT_CONNECTED) {
        s_feishu.ws_connected = true;
        s_feishu.ws_ever_connected = true;
        s_feishu.ws_disconnect_since_ms = 0;
        ESP_LOGI(TAG, "Feishu WS connected");
        return;
    }

    if (event_id == WEBSOCKET_EVENT_DISCONNECTED) {
        free(rx_buf);
        rx_buf = NULL;
        rx_cap = rx_length = 0;
        s_feishu.ws_connected = false;
        if (s_feishu.ws_ever_connected && s_feishu.ws_disconnect_since_ms == 0) {
            s_feishu.ws_disconnect_since_ms = cap_im_feishu_now_ms();
        }
        ESP_LOGW(TAG, "Feishu WS disconnected");
        return;
    }

    if (event_id != WEBSOCKET_EVENT_DATA || !event || event->op_code != WS_TRANSPORT_OPCODES_BINARY) {
        return;
    }

    {
        if (event->payload_len <= 0 || event->payload_len > CLAW_IM_FEISHU_FRAME_BYTES ||
            event->payload_offset < 0 || event->data_len < 0 || event->payload_offset > event->payload_len ||
            event->data_len > event->payload_len - event->payload_offset || (!event->data_ptr && event->data_len)) {
            free(rx_buf);
            rx_buf = NULL;
            rx_cap = rx_length = 0;
            return;
        }
        if (event->payload_offset == 0) {
            free(rx_buf);
            rx_cap = event->payload_len;
            rx_length = 0;
            rx_buf = malloc(rx_cap);
        }
        if (!rx_buf || rx_cap != (size_t)event->payload_len || rx_length != (size_t)event->payload_offset) {
            free(rx_buf);
            rx_buf = NULL;
            rx_cap = rx_length = 0;
            return;
        }
        if (event->data_len)
            memcpy(rx_buf + rx_length, event->data_ptr, event->data_len);
        rx_length += event->data_len;
        if (rx_length == rx_cap) {
            cap_im_feishu_handle_ws_frame(rx_buf, rx_length);
            free(rx_buf);
            rx_buf = NULL;
            rx_cap = rx_length = 0;
        }
    }
}

static void cap_im_feishu_ws_task(void *arg)
{
    (void)arg;

    while (!s_feishu.stop_requested) {
        int64_t connect_started_ms = 0;
        int64_t last_ping_ms = 0;

        if (cap_im_feishu_pull_ws_config() != ESP_OK) {
            if (s_feishu.stop_requested) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(CAP_IM_FEISHU_RECONNECT_DELAY_MS));
            continue;
        }

        {
            esp_websocket_client_config_t ws_config = {
                .uri = s_feishu.ws_url,
                .buffer_size = 2048,
                .task_stack = 16 * 1024,
                .reconnect_timeout_ms = s_feishu.ws_reconnect_interval_ms,
                .network_timeout_ms = 10000,
                .disable_auto_reconnect = false,
                .crt_bundle_attach = esp_crt_bundle_attach,
            };

            s_feishu.ws_client = esp_websocket_client_init(&ws_config);
        }
        if (!s_feishu.ws_client) {
            if (s_feishu.stop_requested) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(CAP_IM_FEISHU_RECONNECT_DELAY_MS));
            continue;
        }

        s_feishu.ws_connected = false;
        s_feishu.ws_ever_connected = false;
        s_feishu.ws_disconnect_since_ms = 0;
        esp_websocket_register_events(s_feishu.ws_client,
                                      WEBSOCKET_EVENT_ANY,
                                      cap_im_feishu_ws_event_handler,
                                      NULL);
        if (esp_websocket_client_start(s_feishu.ws_client) != ESP_OK) {
            ESP_LOGE(TAG, "Feishu WS start failed");
            esp_websocket_client_destroy(s_feishu.ws_client);
            s_feishu.ws_client = NULL;
            if (s_feishu.stop_requested) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(CAP_IM_FEISHU_RECONNECT_DELAY_MS));
            continue;
        }

        connect_started_ms = cap_im_feishu_now_ms();
        while (s_feishu.ws_client && !s_feishu.stop_requested) {
            int64_t now_ms = cap_im_feishu_now_ms();

            if (s_feishu.ws_connected && now_ms - last_ping_ms >= s_feishu.ws_ping_interval_ms) {
                uint8_t *ping = NULL;
                size_t length = 0;
                if (claw_im_feishu_frame_encode_ping(s_feishu.ws_service_id, &ping, &length) == ESP_OK) {
                    if (esp_websocket_client_send_bin(s_feishu.ws_client, (const char *)ping, length, pdMS_TO_TICKS(1000)) != (int)length)
                        ESP_LOGW(TAG, "Feishu heartbeat send failed");
                }
                free(ping);
                last_ping_ms = now_ms;
            }

            if (!s_feishu.ws_ever_connected) {
                if (!esp_websocket_client_is_connected(s_feishu.ws_client) &&
                        now_ms - connect_started_ms >= CAP_IM_FEISHU_INITIAL_CONNECT_TIMEOUT_MS) {
                    ESP_LOGW(TAG, "Feishu WS initial connect timeout");
                    break;
                }
            } else if (!esp_websocket_client_is_connected(s_feishu.ws_client) && !s_feishu.ws_connected) {
                if (s_feishu.ws_disconnect_since_ms == 0) {
                    s_feishu.ws_disconnect_since_ms = now_ms;
                }
                if (now_ms - s_feishu.ws_disconnect_since_ms >=
                        s_feishu.ws_reconnect_interval_ms + s_feishu.ws_reconnect_nonce_ms + 5000) {
                    ESP_LOGW(TAG, "Feishu WS reconnect grace expired");
                    break;
                }
            }

            vTaskDelay(pdMS_TO_TICKS(200));
        }

        if (s_feishu.ws_client) {
            esp_websocket_client_stop(s_feishu.ws_client);
            esp_websocket_client_destroy(s_feishu.ws_client);
            s_feishu.ws_client = NULL;
        }
        s_feishu.ws_connected = false;
        if (!s_feishu.stop_requested) {
            vTaskDelay(pdMS_TO_TICKS(CAP_IM_FEISHU_RECONNECT_DELAY_MS));
        }
    }

    s_feishu.ws_client = NULL;
    s_feishu.ws_task = NULL;
    claw_task_delete(NULL);
}

static esp_err_t cap_im_feishu_gateway_init(void)
{
    if (!s_feishu.app_id[0] || !s_feishu.app_secret[0]) {
        ESP_LOGW(TAG, "Feishu credentials not configured");
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Feishu configured (app_id=%.8s...)", s_feishu.app_id);
    return ESP_OK;
}

static esp_err_t cap_im_feishu_start_backend(void)
{
    return cap_im_feishu_start();
}

static esp_err_t cap_im_feishu_stop_backend(void)
{
    return cap_im_feishu_stop();
}

static esp_err_t cap_im_feishu_gateway_send_message(const claw_im_gateway_message_t *message, void *ctx)
{
    (void)ctx;
    return claw_im_feishu_api_send_message(s_feishu.api, message);
}
static esp_err_t cap_im_feishu_gateway_send_image(const claw_im_gateway_media_t *media, void *ctx)
{
    (void)ctx;
    return claw_im_feishu_api_send_image(s_feishu.api, media);
}
static esp_err_t cap_im_feishu_gateway_send_file(const claw_im_gateway_media_t *media, void *ctx)
{
    (void)ctx;
    return claw_im_feishu_api_send_file(s_feishu.api, media);
}

static bool cap_im_feishu_gateway_ready(void *user_ctx)
{
    claw_cap_state_t state;
    return claw_cap_get_group_state(user_ctx, &state) == ESP_OK && state == CLAW_CAP_STATE_STARTED;
}

static const claw_im_gateway_platform_ops_t s_feishu_gateway_ops = {
    .is_ready = cap_im_feishu_gateway_ready,
    .send_message = cap_im_feishu_gateway_send_message,
    .send_image = cap_im_feishu_gateway_send_image,
    .send_file = cap_im_feishu_gateway_send_file,
};

static esp_err_t cap_im_feishu_gateway_start(void)
{
    esp_err_t err;
    err = claw_im_gateway_set_platform_enabled(s_gateway, "feishu", true);
    if (err != ESP_OK) return err;
    err = cap_im_feishu_start_backend();
    if (err != ESP_OK) {
        (void)claw_im_gateway_set_platform_enabled(s_gateway, "feishu", false);
    }
    return err;
}
static esp_err_t cap_im_feishu_gateway_stop(void)
{
    esp_err_t err;
    err = claw_im_gateway_drain_platform(s_gateway, "feishu", 0);
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) return err;
    atomic_store(&s_feishu.stop_requested, true);
    err = claw_im_gateway_drain_platform(s_gateway, "feishu", 5000);
    if (err != ESP_OK) return err;
    return cap_im_feishu_stop_backend();
}

static const claw_cap_descriptor_t s_feishu_descriptors[] = {
    {
        .id = "feishu_gateway",
        .name = "feishu_gateway",
        .family = "im",
        .description = "Feishu WebSocket gateway event source.",
        .kind = CLAW_CAP_KIND_EVENT_SOURCE,
        .cap_flags = CLAW_CAP_FLAG_EMITS_EVENTS | CLAW_CAP_FLAG_SUPPORTS_LIFECYCLE,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{}}",
        .init = cap_im_feishu_gateway_init,
        .start = cap_im_feishu_gateway_start,
        .stop = cap_im_feishu_gateway_stop,
    },
};

static const claw_cap_group_t s_feishu_group = {
    .group_id = "cap_im_feishu",
    .descriptors = s_feishu_descriptors,
    .descriptor_count = sizeof(s_feishu_descriptors) / sizeof(s_feishu_descriptors[0]),
};

esp_err_t cap_im_feishu_register_group(claw_im_gateway_handle_t gateway)
{
    if (!gateway || (s_gateway && s_gateway != gateway)) return ESP_ERR_INVALID_STATE;
    s_gateway = gateway;
    cap_im_feishu_init_defaults();
    esp_err_t err;
    err = claw_im_gateway_register_platform(gateway, &(claw_im_gateway_platform_config_t) {
        .channel = "feishu", .ops = &s_feishu_gateway_ops, .user_ctx = (void *)s_feishu_group.group_id,
    });
    if (err != ESP_OK) return err;
    return claw_cap_group_exists(s_feishu_group.group_id) ? ESP_OK : claw_cap_register_group(&s_feishu_group);
}

esp_err_t cap_im_feishu_set_credentials(const char *app_id, const char *app_secret)
{
    if (!s_feishu_initialized) return ESP_ERR_INVALID_STATE;
    if (!app_id || !app_secret || strlen(app_id) >= sizeof(s_feishu.app_id) || strlen(app_secret) >= sizeof(s_feishu.app_secret))
        return ESP_ERR_INVALID_ARG;
    if (s_feishu.api && !strcmp(s_feishu.app_id, app_id) && !strcmp(s_feishu.app_secret, app_secret)) return ESP_OK;
    if (s_feishu.ws_task || s_feishu.attachment_task) return ESP_ERR_INVALID_STATE;
    claw_im_feishu_api_handle_t next = NULL;
    esp_err_t err = claw_im_feishu_api_create(&(claw_im_feishu_api_config_t){.app_id = app_id, .app_secret = app_secret,
        .stop_requested = cap_im_feishu_attachment_cancelled, .stop_ctx = &s_feishu.stop_requested}, &next);
    if (err != ESP_OK) return err;
    claw_im_feishu_api_delete(s_feishu.api);
    s_feishu.api = next;
    strcpy(s_feishu.app_id, app_id); strcpy(s_feishu.app_secret, app_secret);
    return ESP_OK;
}

esp_err_t cap_im_feishu_set_attachment_config(const cap_im_feishu_attachment_config_t *config)
{
    if (!s_feishu_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }

    s_feishu.enable_inbound_attachments = config->enable_inbound_attachments;
    s_feishu.max_inbound_file_bytes = config->max_inbound_file_bytes;
    if (config->storage_root_dir) {
        strlcpy(s_feishu.attachment_root_dir,
                config->storage_root_dir,
                sizeof(s_feishu.attachment_root_dir));
    } else {
        s_feishu.attachment_root_dir[0] = '\0';
    }
    return ESP_OK;
}

esp_err_t cap_im_feishu_start(void)
{
    if (!s_feishu_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    BaseType_t ok;

    if (!s_feishu.app_id[0] || !s_feishu.app_secret[0]) {
        ESP_LOGW(TAG, "Feishu not configured, skip start");
        return ESP_OK;
    }
    if (s_feishu.ws_task) {
        return ESP_OK;
    }
    if (!s_feishu.attachment_queue) {
        s_feishu.attachment_queue = xQueueCreate(CAP_IM_FEISHU_ATTACHMENT_QUEUE_LEN,
                                                 sizeof(cap_im_feishu_attachment_job_t *));
        if (!s_feishu.attachment_queue) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (!s_feishu.attachment_task) {
        ok = claw_task_create(&(claw_task_config_t){
                                  .name = "feishu_attach",
                                  .stack_size = 8192,
                                  .priority = 5,
                                  .core_id = tskNO_AFFINITY,
                                  .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM,
                              },
                              cap_im_feishu_attachment_task,
                              NULL,
                              &s_feishu.attachment_task);
        if (ok != pdPASS) {
            vQueueDelete(s_feishu.attachment_queue);
            s_feishu.attachment_queue = NULL;
            s_feishu.attachment_task = NULL;
            return ESP_ERR_NO_MEM;
        }
    }

    s_feishu.stop_requested = false;
    ok = claw_task_create(&(claw_task_config_t){
                              .name = "feishu_ws",
                              .stack_size = 8192,
                              .priority = 5,
                              .core_id = tskNO_AFFINITY,
                              .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM,
                          },
                          cap_im_feishu_ws_task,
                          NULL,
                          &s_feishu.ws_task);
    if (ok != pdPASS) {
        if (s_feishu.attachment_task) {
            claw_task_delete(s_feishu.attachment_task);
            s_feishu.attachment_task = NULL;
        }
        if (s_feishu.attachment_queue) {
            vQueueDelete(s_feishu.attachment_queue);
            s_feishu.attachment_queue = NULL;
        }
        s_feishu.ws_task = NULL;
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

esp_err_t cap_im_feishu_stop(void)
{
    TickType_t deadline = 0;

    if (!s_feishu.ws_task && !s_feishu.attachment_task) {
        return ESP_OK;
    }

    s_feishu.stop_requested = true;
    if (s_feishu.ws_client) {
        esp_websocket_client_stop(s_feishu.ws_client);
    }

    deadline = xTaskGetTickCount() + pdMS_TO_TICKS(5000);
    while ((s_feishu.ws_task || s_feishu.attachment_task) && xTaskGetTickCount() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (s_feishu.ws_task || s_feishu.attachment_task) {
        ESP_LOGW(TAG, "Feishu stop timed out");
        return ESP_ERR_TIMEOUT;
    }
    if (s_feishu.attachment_queue) {
        cap_im_feishu_attachment_job_t *job = NULL;

        while (xQueueReceive(s_feishu.attachment_queue, &job, 0) == pdTRUE) {
            cap_im_feishu_free_attachment_job(job);
        }
        vQueueDelete(s_feishu.attachment_queue);
        s_feishu.attachment_queue = NULL;
    }

    s_feishu.ws_client = NULL;
    s_feishu.ws_connected = false;
    return ESP_OK;
}
