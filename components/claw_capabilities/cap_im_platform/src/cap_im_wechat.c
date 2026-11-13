/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cap_im_wechat.h"
#include "claw_utils_string.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "claw_im_attachment.h"
#include "claw_im_wechat_cipher.h"
#include "claw_im_wechat_http.h"
#include "claw_im_wechat_api.h"
#include "claw_im_wechat_download.h"
#include "claw_utils_time.h"
#include "claw_json.h"
#include "cJSON.h"
#include "claw_cap.h"
#include "claw_task.h"
#include "claw_im_gateway.h"
#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

static claw_im_gateway_handle_t s_gateway; // Explicitly bound by application registration.
static bool cap_im_wechat_attachment_cancelled(void *ctx) { return atomic_load((atomic_bool *)ctx); }
static const char *TAG = "cap_im_wechat";

#define CAP_IM_WECHAT_MAX_MSG_LEN 4000
#define CAP_IM_WECHAT_POLL_TIMEOUT_MS 35000
#define CAP_IM_WECHAT_RETRY_DELAY_MS 2000
#define CAP_IM_WECHAT_DEDUP_CACHE_SIZE 64
#define CAP_IM_WECHAT_CONTEXT_CACHE_SIZE 32
#define CAP_IM_WECHAT_STAGE_CACHE_SIZE 32
#define CAP_IM_WECHAT_STAGE_LIMIT 5
#define CAP_IM_WECHAT_PATH_BUF_SIZE 256
#define CAP_IM_WECHAT_NAME_BUF_SIZE 96
#define CAP_IM_WECHAT_URL_BUF_SIZE 384
#define CAP_IM_WECHAT_TOKEN_SIZE 256
#define CAP_IM_WECHAT_BASE_URL_SIZE 160
#define CAP_IM_WECHAT_ACCOUNT_ID_SIZE 64
#define CAP_IM_WECHAT_APP_ID_SIZE 64
#define CAP_IM_WECHAT_CLIENT_VERSION_SIZE 32
#define CAP_IM_WECHAT_ROUTE_TAG_SIZE 64
#define CAP_IM_WECHAT_CLIENT_ID_SIZE 48
#define CAP_IM_WECHAT_BODY_BUF_SIZE 1536
#define CAP_IM_WECHAT_ATTACHMENT_KEY_SIZE 64
#define CAP_IM_WECHAT_ATTACHMENTS_MAX 16
#define CAP_IM_WECHAT_DEFAULT_BASE_URL "https://ilinkai.weixin.qq.com"
#define CAP_IM_WECHAT_DEFAULT_CDN_BASE_URL "https://novac2c.cdn.weixin.qq.com/c2c"
#define CAP_IM_WECHAT_DEFAULT_APP_ID "bot"
#define CAP_IM_WECHAT_DEFAULT_CLIENT_VERSION "131329"

typedef struct {
    char chat_id[72];
    char context_token[160];
} cap_im_wechat_context_entry_t;

typedef struct {
    char chat_id[72];
    uint8_t consecutive_stage_count;
} cap_im_wechat_stage_entry_t;

typedef enum {
    CAP_IM_WECHAT_STAGE_SEND_ORIGINAL = 0,
    CAP_IM_WECHAT_STAGE_SEND_LIMIT_NOTICE = 1,
    CAP_IM_WECHAT_STAGE_SKIP = 2,
} cap_im_wechat_stage_send_mode_t;

typedef struct {
    char token[CAP_IM_WECHAT_TOKEN_SIZE];
    char base_url[CAP_IM_WECHAT_BASE_URL_SIZE];
    char cdn_base_url[CAP_IM_WECHAT_BASE_URL_SIZE];
    char account_id[CAP_IM_WECHAT_ACCOUNT_ID_SIZE];
    char app_id[CAP_IM_WECHAT_APP_ID_SIZE];
    char client_version[CAP_IM_WECHAT_CLIENT_VERSION_SIZE];
    char route_tag[CAP_IM_WECHAT_ROUTE_TAG_SIZE];
    char attachment_root_dir[CAP_IM_WECHAT_PATH_BUF_SIZE];
    size_t max_inbound_file_bytes;
    bool enable_inbound_attachments;
    bool configured;
    atomic_bool stop_requested;
    int poll_timeout_ms;
    char *sync_buf;
    TaskHandle_t poll_task;
    SemaphoreHandle_t lock;
    uint64_t seen_msg_keys[CAP_IM_WECHAT_DEDUP_CACHE_SIZE];
    size_t seen_msg_idx;
    cap_im_wechat_context_entry_t context_cache[CAP_IM_WECHAT_CONTEXT_CACHE_SIZE];
    size_t context_idx;
    cap_im_wechat_stage_entry_t stage_cache[CAP_IM_WECHAT_STAGE_CACHE_SIZE];
    size_t stage_idx;
} cap_im_wechat_state_t;

static cap_im_wechat_state_t *s_wechat_state = NULL;
#define s_wechat (*s_wechat_state)

static void cap_im_wechat_init_defaults(cap_im_wechat_state_t *state)
{
    if (!state) {
        return;
    }

    strlcpy(state->base_url, CAP_IM_WECHAT_DEFAULT_BASE_URL, sizeof(state->base_url));
    strlcpy(state->cdn_base_url,
            CAP_IM_WECHAT_DEFAULT_CDN_BASE_URL,
            sizeof(state->cdn_base_url));
    strlcpy(state->account_id, "default", sizeof(state->account_id));
    strlcpy(state->app_id, CAP_IM_WECHAT_DEFAULT_APP_ID, sizeof(state->app_id));
    strlcpy(state->client_version,
            CAP_IM_WECHAT_DEFAULT_CLIENT_VERSION,
            sizeof(state->client_version));
    state->max_inbound_file_bytes = 2 * 1024 * 1024;
    state->poll_timeout_ms = CAP_IM_WECHAT_POLL_TIMEOUT_MS;
}

static esp_err_t cap_im_wechat_ensure_state(void)
{
    if (s_wechat_state) {
        return ESP_OK;
    }

    s_wechat_state = calloc(1, sizeof(*s_wechat_state));
    if (!s_wechat_state) {
        return ESP_ERR_NO_MEM;
    }

    atomic_init(&s_wechat_state->stop_requested, false);
    cap_im_wechat_init_defaults(s_wechat_state);
    return ESP_OK;
}

static void cap_im_wechat_free_state(void)
{
    if (!s_wechat_state) {
        return;
    }

    free(s_wechat.sync_buf);
    s_wechat.sync_buf = NULL;
    if (s_wechat.lock) {
        vSemaphoreDelete(s_wechat.lock);
        s_wechat.lock = NULL;
    }

    free(s_wechat_state);
    s_wechat_state = NULL;
}

static int64_t cap_im_wechat_now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static esp_err_t cap_im_wechat_lock(void)
{
    esp_err_t err = cap_im_wechat_ensure_state();

    if (err != ESP_OK) {
        return err;
    }

    if (!s_wechat.lock) {
        s_wechat.lock = xSemaphoreCreateMutex();
        if (!s_wechat.lock) {
            return ESP_ERR_NO_MEM;
        }
    }

    return xSemaphoreTake(s_wechat.lock, pdMS_TO_TICKS(1000)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

static void cap_im_wechat_unlock(void)
{
    if (s_wechat.lock) {
        xSemaphoreGive(s_wechat.lock);
    }
}

static uint64_t cap_im_wechat_fnv1a64(const char *text)
{
    uint64_t hash = 1469598103934665603ULL;

    if (!text) {
        return hash;
    }

    while (*text) {
        hash ^= (unsigned char)(*text++);
        hash *= 1099511628211ULL;
    }

    return hash;
}

static bool cap_im_wechat_dedup_check_and_record(const char *message_id)
{
    uint64_t key;
    size_t i;

    if (!message_id || !message_id[0]) {
        return false;
    }

    key = cap_im_wechat_fnv1a64(message_id);
    for (i = 0; i < CAP_IM_WECHAT_DEDUP_CACHE_SIZE; i++) {
        if (s_wechat.seen_msg_keys[i] == key) {
            return true;
        }
    }

    s_wechat.seen_msg_keys[s_wechat.seen_msg_idx] = key;
    s_wechat.seen_msg_idx =
        (s_wechat.seen_msg_idx + 1) % CAP_IM_WECHAT_DEDUP_CACHE_SIZE;
    return false;
}

static const char *cap_im_wechat_string_value(cJSON *item)
{
    return cJSON_IsString(item) && item->valuestring ? item->valuestring : NULL;
}

static cJSON *cap_im_wechat_require_object(cJSON *root, const char *key)
{
    cJSON *item = NULL;

    if (!root || !key) {
        return NULL;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsObject(item) ? item : NULL;
}

static cJSON *cap_im_wechat_require_array(cJSON *root, const char *key)
{
    cJSON *item = NULL;

    if (!root || !key) {
        return NULL;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsArray(item) ? item : NULL;
}

static int cap_im_wechat_int_value(cJSON *item, int fallback)
{
    if (cJSON_IsNumber(item)) {
        return item->valueint;
    }
    return fallback;
}

static bool cap_im_wechat_json_has_success_code(cJSON *root)
{
    cJSON *item = NULL;

    if (!cJSON_IsObject(root)) {
        return false;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "ret");
    if (item && (!cJSON_IsNumber(item) || item->valuedouble != 0)) {
        return false;
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "errcode");
    if (item && (!cJSON_IsNumber(item) || item->valuedouble != 0)) {
        return false;
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (item && (!cJSON_IsNumber(item) || item->valuedouble != 0)) {
        return false;
    }

    return true;
}

static int64_t cap_im_wechat_int64_value(cJSON *item, int64_t fallback)
{
    if (cJSON_IsNumber(item)) {
        return (int64_t)item->valuedouble;
    }
    if (cJSON_IsString(item) && item->valuestring && item->valuestring[0]) {
        return strtoll(item->valuestring, NULL, 10);
    }
    return fallback;
}

static esp_err_t cap_im_wechat_context_remember(const char *chat_id, const char *token)
{
    if (!token || !*token) return ESP_OK;
    if (!chat_id || !*chat_id || strlen(chat_id) >= sizeof(s_wechat.context_cache[0].chat_id) ||
        strlen(token) >= sizeof(s_wechat.context_cache[0].context_token)) return ESP_ERR_INVALID_SIZE;
    esp_err_t err = cap_im_wechat_lock();
    if (err != ESP_OK) return err;
    size_t slot = CAP_IM_WECHAT_CONTEXT_CACHE_SIZE;
    for (size_t i = 0; i < CAP_IM_WECHAT_CONTEXT_CACHE_SIZE; i++)
        if (!strcmp(s_wechat.context_cache[i].chat_id, chat_id)) { slot = i; break; }
    if (slot == CAP_IM_WECHAT_CONTEXT_CACHE_SIZE) {
        slot = s_wechat.context_idx;
        s_wechat.context_idx = (slot + 1) % CAP_IM_WECHAT_CONTEXT_CACHE_SIZE;
    }
    strcpy(s_wechat.context_cache[slot].chat_id, chat_id);
    strcpy(s_wechat.context_cache[slot].context_token, token);
    cap_im_wechat_unlock(); return ESP_OK;
}
static esp_err_t cap_im_wechat_api_snapshot(const char *chat, claw_im_wechat_api_handle_t *out, char **context)
{
    *out = NULL; if (context) *context = NULL;
    esp_err_t err = cap_im_wechat_lock();
    if (err != ESP_OK) return err;
    err = claw_im_wechat_api_create(&(claw_im_wechat_api_config_t){
        .token = s_wechat.token, .base_url = s_wechat.base_url, .cdn_base_url = s_wechat.cdn_base_url,
        .app_id = s_wechat.app_id, .client_version = s_wechat.client_version, .route_tag = s_wechat.route_tag,
        .stop_requested = cap_im_wechat_attachment_cancelled, .stop_ctx = &s_wechat.stop_requested}, out);
    for (size_t i = 0; err == ESP_OK && chat && context && i < CAP_IM_WECHAT_CONTEXT_CACHE_SIZE; i++) {
        const cap_im_wechat_context_entry_t *entry = &s_wechat.context_cache[i];
        if (!strcmp(entry->chat_id, chat) && *entry->context_token) {
            size_t size = strlen(entry->context_token) + 1;
            *context = malloc(size);
            if (!*context) err = ESP_ERR_NO_MEM;
            else memcpy(*context, entry->context_token, size);
            break;
        }
    }
    cap_im_wechat_unlock();
    if (err != ESP_OK) { claw_im_wechat_api_delete(*out); *out = NULL; }
    return err;
}

static cap_im_wechat_stage_entry_t *cap_im_wechat_stage_entry_find_or_create(const char *chat_id)
{
    size_t slot;

    if (!chat_id || !chat_id[0]) {
        return NULL;
    }

    for (size_t i = 0; i < CAP_IM_WECHAT_STAGE_CACHE_SIZE; i++) {
        if (strcmp(s_wechat.stage_cache[i].chat_id, chat_id) == 0) {
            return &s_wechat.stage_cache[i];
        }
    }

    slot = s_wechat.stage_idx;
    s_wechat.stage_idx = (s_wechat.stage_idx + 1) % CAP_IM_WECHAT_STAGE_CACHE_SIZE;
    memset(&s_wechat.stage_cache[slot], 0, sizeof(s_wechat.stage_cache[slot]));
    strlcpy(s_wechat.stage_cache[slot].chat_id,
            chat_id,
            sizeof(s_wechat.stage_cache[slot].chat_id));
    return &s_wechat.stage_cache[slot];
}

static cap_im_wechat_stage_send_mode_t cap_im_wechat_stage_send_mode_for_event(const char *chat_id,
                                                                               const char *event_type)
{
    cap_im_wechat_stage_entry_t *entry = NULL;

    if (!chat_id || !chat_id[0]) {
        return CAP_IM_WECHAT_STAGE_SEND_ORIGINAL;
    }

    if (cap_im_wechat_lock() != ESP_OK) {
        ESP_LOGW(TAG, "stage limiter lock failed for chat=%s; sending message", chat_id);
        return CAP_IM_WECHAT_STAGE_SEND_ORIGINAL;
    }

    entry = cap_im_wechat_stage_entry_find_or_create(chat_id);
    if (!entry) {
        cap_im_wechat_unlock();
        return CAP_IM_WECHAT_STAGE_SEND_ORIGINAL;
    }

    if (event_type && strcmp(event_type, "agent_stage") == 0) {
        if (entry->consecutive_stage_count < UINT8_MAX) {
            entry->consecutive_stage_count++;
        }
        if (entry->consecutive_stage_count <= CAP_IM_WECHAT_STAGE_LIMIT) {
            cap_im_wechat_unlock();
            return CAP_IM_WECHAT_STAGE_SEND_ORIGINAL;
        }
        if (entry->consecutive_stage_count == CAP_IM_WECHAT_STAGE_LIMIT + 1) {
            cap_im_wechat_unlock();
            return CAP_IM_WECHAT_STAGE_SEND_LIMIT_NOTICE;
        }
        cap_im_wechat_unlock();
        return CAP_IM_WECHAT_STAGE_SKIP;
    } else {
        entry->consecutive_stage_count = 0;
    }

    cap_im_wechat_unlock();
    return CAP_IM_WECHAT_STAGE_SEND_ORIGINAL;
}

static esp_err_t cap_im_wechat_publish_inbound_text(const char *chat_id,
                                                    const char *sender_id,
                                                    const char *message_id,
                                                    const char *content)
{
    if (!content || !content[0]) {
        return ESP_OK;
    }

    return claw_im_gateway_publish_inbound(s_gateway, &(claw_im_gateway_inbound_event_t) {
        .source_cap = "wechat_gateway",
        .channel = "wechat",
        .chat_id = chat_id,
        .sender_id = sender_id,
        .message_id = message_id,
        .event_type = "message",
        .content_type = "text",
        .text = content,
        .timestamp_ms = claw_utils_time_now_ms(),
    });
}

static esp_err_t cap_im_wechat_publish_attachment_event(const char *chat_id,
                                                        const char *sender_id,
                                                        const char *message_id,
                                                        const char *content_type,
                                                        const char *payload_json)
{
    if (!chat_id || !message_id || !content_type || !payload_json) {
        return ESP_ERR_INVALID_ARG;
    }

    return claw_im_gateway_publish_inbound(s_gateway, &(claw_im_gateway_inbound_event_t) {
        .source_cap = "wechat_gateway",
        .channel = "wechat",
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

static esp_err_t cap_im_wechat_hex_decode(const char *hex, unsigned char *out, size_t size, size_t *length)
{
    if (!hex || !out || !length || size < CLAW_IM_WECHAT_AES_BYTES) return ESP_ERR_INVALID_ARG;
    *length = 0;
    esp_err_t err = claw_im_wechat_key_decode_hex(hex, strlen(hex), out);
    if (err == ESP_OK) *length = CLAW_IM_WECHAT_AES_BYTES;
    return err;
}
static esp_err_t cap_im_wechat_base64_encode(const unsigned char *input,
                                             size_t input_len,
                                             char *out,
                                             size_t out_size)
{
    size_t out_len = 0;
    int ret;

    if (!input || !out || out_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    ret = mbedtls_base64_encode((unsigned char *)out,
                                out_size,
                                &out_len,
                                input,
                                input_len);
    if (ret != 0 || out_len + 1 > out_size) {
        return ESP_FAIL;
    }

    out[out_len] = '\0';
    return ESP_OK;
}

static bool cap_im_wechat_url_char_is_unreserved(unsigned char ch)
{
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
           ch == '-' || ch == '_' || ch == '.' || ch == '~';
}

static esp_err_t cap_im_wechat_url_encode_dup(const char *input, char **out)
{
    static const char hex_digits[] = "0123456789ABCDEF";
    char *buf = NULL;
    char *cursor = NULL;
    size_t input_len;
    size_t i;

    if (!input || !out) {
        return ESP_ERR_INVALID_ARG;
    }

    input_len = strnlen(input, CLAW_IM_WECHAT_HTTP_URL_BYTES);
    if (input_len == CLAW_IM_WECHAT_HTTP_URL_BYTES) return ESP_ERR_INVALID_SIZE;
    buf = calloc(1, input_len * 3 + 1);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }

    cursor = buf;
    for (i = 0; i < input_len; i++) {
        unsigned char ch = (unsigned char)input[i];

        if (cap_im_wechat_url_char_is_unreserved(ch)) {
            *cursor++ = (char)ch;
            continue;
        }

        *cursor++ = '%';
        *cursor++ = hex_digits[(ch >> 4) & 0x0F];
        *cursor++ = hex_digits[ch & 0x0F];
    }

    *cursor = '\0';
    *out = buf;
    return ESP_OK;
}

static esp_err_t cap_im_wechat_download_attachment(const char *chat_id, const char *sender_id,
    const char *message_id, int ordinal, const char *kind, const char *mime, const char *filename,
    const char *full_url, const char *encrypted_param, const char *aes_key)
{
    struct saved_t { char directory[CAP_IM_WECHAT_PATH_BUF_SIZE], name[CAP_IM_WECHAT_NAME_BUF_SIZE], path[CAP_IM_WECHAT_PATH_BUF_SIZE]; char *fallback, *payload; size_t bytes; };
    struct saved_t *saved = calloc(1, sizeof(*saved));
    if (!saved) return ESP_ERR_NO_MEM;
    esp_err_t err = ESP_OK;
    if (encrypted_param && *encrypted_param) {
        char *encoded = NULL;
        err = cap_im_wechat_url_encode_dup(encrypted_param, &encoded);
        if (err == ESP_OK && asprintf(&saved->fallback, "%s/download?encrypted_query_param=%s", s_wechat.cdn_base_url, encoded) < 0)
            err = ESP_ERR_NO_MEM;
        free(encoded);
    }
    char extension[CLAW_IM_ATTACHMENT_EXT_BYTES], file_id[CAP_IM_WECHAT_ATTACHMENT_KEY_SIZE];
    claw_im_attachment_guess_extension(full_url, filename, mime, extension);
    int length = snprintf(file_id, sizeof(file_id), "%s:%d", message_id, ordinal);
    if (err == ESP_OK && (length < 0 || (size_t)length >= sizeof(file_id))) err = ESP_ERR_INVALID_SIZE;
    if (err == ESP_OK) err = claw_im_attachment_build_saved_paths(s_wechat.attachment_root_dir, "wechat", chat_id,
        file_id, kind, extension, saved->directory, sizeof(saved->directory), saved->name, sizeof(saved->name), saved->path, sizeof(saved->path));
    const claw_im_gateway_control_t control = {
        .stop_requested = cap_im_wechat_attachment_cancelled, .ctx = &s_wechat.stop_requested};
    if (err == ESP_OK) err = claw_im_wechat_download_file(&(claw_im_wechat_download_config_t){
        .url = full_url && *full_url ? full_url : saved->fallback,
        .fallback_url = full_url && *full_url ? saved->fallback : NULL, .path = saved->path,
        .aes_key_base64 = aes_key, .max_plaintext_bytes = s_wechat.max_inbound_file_bytes, .control = &control}, &saved->bytes);
    if (err == ESP_OK) err = claw_im_attachment_build_payload_json(&(claw_im_attachment_payload_config_t){
        .platform = "wechat", .attachment_kind = kind, .saved_path = saved->path,
        .saved_dir = saved->directory, .saved_name = saved->name, .original_filename = filename, .mime = mime,
        .source_key = "message_id", .source_value = message_id, .size_bytes = saved->bytes,
        .saved_at_ms = claw_utils_time_now_ms()}, &saved->payload);
    if (err == ESP_OK) err = cap_im_wechat_publish_attachment_event(chat_id, sender_id, message_id, mime, saved->payload);
    free(saved->payload); free(saved->fallback); free(saved);
    return err;
}

static esp_err_t cap_im_wechat_item_aes_key(cJSON *item, char *encoded, size_t size, const char **out)
{
    *out = NULL;
    const char *names[] = {"image_item", "file_item", "video_item", "voice_item"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
        cJSON *part = cJSON_GetObjectItemCaseSensitive(item, names[i]);
        if (!part) continue;
        if (!cJSON_IsObject(part)) return ESP_ERR_INVALID_RESPONSE;
        cJSON *raw_key = i == 0 ? cJSON_GetObjectItemCaseSensitive(part, "aeskey") : NULL;
        if (raw_key && (!cJSON_IsString(raw_key) || *raw_key->valuestring)) {
            unsigned char key[16]; size_t key_size = 0;
            const char *hex = cJSON_GetStringValue(raw_key);
            esp_err_t err = cap_im_wechat_hex_decode(hex, key, sizeof(key), &key_size);
            if (err == ESP_OK) err = cap_im_wechat_base64_encode(key, key_size, encoded, size);
            memset(key, 0, sizeof(key));
            if (err == ESP_OK) *out = encoded;
            return err;
        }
        cJSON *media = cJSON_GetObjectItemCaseSensitive(part, "media");
        if (media && !cJSON_IsObject(media)) return ESP_ERR_INVALID_RESPONSE;
        cJSON *key = cJSON_GetObjectItemCaseSensitive(media, "aes_key");
        if (key && !cJSON_IsString(key)) return ESP_ERR_INVALID_RESPONSE;
        *out = cJSON_GetStringValue(key);
        return ESP_OK;
    }
    return ESP_OK;
}

static const char *cap_im_wechat_item_full_url(cJSON *item)
{
    cJSON *media = NULL;
    cJSON *holder = NULL;

    holder = cap_im_wechat_require_object(item, "image_item");
    if (!holder) {
        holder = cap_im_wechat_require_object(item, "file_item");
    }
    if (!holder) {
        holder = cap_im_wechat_require_object(item, "video_item");
    }
    if (!holder) {
        holder = cap_im_wechat_require_object(item, "voice_item");
    }
    if (!holder) {
        return NULL;
    }

    media = cap_im_wechat_require_object(holder, "media");
    if (!media) {
        return NULL;
    }

    return cap_im_wechat_string_value(cJSON_GetObjectItemCaseSensitive(media, "full_url"));
}

static const char *cap_im_wechat_item_download_param(cJSON *item)
{
    cJSON *media = NULL;
    cJSON *holder = NULL;

    holder = cap_im_wechat_require_object(item, "image_item");
    if (!holder) {
        holder = cap_im_wechat_require_object(item, "file_item");
    }
    if (!holder) {
        holder = cap_im_wechat_require_object(item, "video_item");
    }
    if (!holder) {
        holder = cap_im_wechat_require_object(item, "voice_item");
    }
    if (!holder) {
        return NULL;
    }

    media = cap_im_wechat_require_object(holder, "media");
    if (!media) {
        return NULL;
    }

    return cap_im_wechat_string_value(
               cJSON_GetObjectItemCaseSensitive(media, "encrypt_query_param"));
}

static const char *cap_im_wechat_item_file_name(cJSON *item)
{
    cJSON *file_item = cap_im_wechat_require_object(item, "file_item");

    if (!file_item) {
        return NULL;
    }

    return cap_im_wechat_string_value(cJSON_GetObjectItemCaseSensitive(file_item, "file_name"));
}

static esp_err_t cap_im_wechat_process_media_item(cJSON *item,
                                                  const char *chat_id,
                                                  const char *sender_id,
                                                  const char *message_id, int ordinal)
{
    const char *full_url = NULL;
    const char *download_param = NULL;
    const char *aes_key = NULL;
    const char *file_name = NULL;
    const char *kind = NULL;
    const char *content_type = NULL;
    esp_err_t err;
    int type;

    if (!s_wechat.enable_inbound_attachments) {
        return ESP_OK;
    }

    type = cap_im_wechat_int_value(cJSON_GetObjectItemCaseSensitive(item, "type"), 0);
    switch (type) {
    case 2:
        kind = "image";
        content_type = "image/jpeg";
        file_name = "image.jpg";
        break;
    case 3:
        kind = "voice";
        content_type = "audio/silk";
        file_name = "voice.silk";
        break;
    case 4:
        kind = "file";
        content_type = "application/octet-stream";
        file_name = cap_im_wechat_item_file_name(item);
        break;
    case 5:
        kind = "video";
        content_type = "video/mp4";
        file_name = "video.mp4";
        break;
    default:
        return ESP_OK;
    }

    full_url = cap_im_wechat_item_full_url(item);
    download_param = cap_im_wechat_item_download_param(item);
    char encoded_key[48];
    err = cap_im_wechat_item_aes_key(item, encoded_key, sizeof(encoded_key), &aes_key);
    if (err != ESP_OK) return err;

    if ((!full_url || !full_url[0]) && (!download_param || !download_param[0])) {
        ESP_LOGW(TAG, "wechat item missing media url");
        return ESP_FAIL;
    }

    return cap_im_wechat_download_attachment(chat_id, sender_id, message_id, ordinal, kind, content_type,
        file_name, full_url, download_param, aes_key);
}

static void cap_im_wechat_append_text(char *buf, size_t buf_size, const char *text)
{
    if (!buf || !buf_size || !text || !text[0]) {
        return;
    }

    if (buf[0]) {
        strlcat(buf, "\n", buf_size);
    }
    strlcat(buf, text, buf_size);
}

static esp_err_t cap_im_wechat_process_message(cJSON *msg)
{
    cJSON *item_list = NULL;
    cJSON *item = NULL;
    char message_id_buf[32];
    char *text_buf = NULL;
    const char *from_user_id = NULL;
    const char *group_id = NULL;
    const char *context_token = NULL;
    const char *chat_id = NULL;
    int item_count;
    int i;

    if (!cJSON_IsObject(msg)) {
        return ESP_ERR_INVALID_ARG;
    }

    text_buf = calloc(1, CAP_IM_WECHAT_MAX_MSG_LEN + 1);
    if (!text_buf) {
        return ESP_ERR_NO_MEM;
    }

    from_user_id =
        cap_im_wechat_string_value(cJSON_GetObjectItemCaseSensitive(msg, "from_user_id"));
    group_id =
        cap_im_wechat_string_value(cJSON_GetObjectItemCaseSensitive(msg, "group_id"));
    context_token =
        cap_im_wechat_string_value(cJSON_GetObjectItemCaseSensitive(msg, "context_token"));
    chat_id = (group_id && group_id[0]) ? group_id : from_user_id;
    if (!chat_id || !chat_id[0]) {
        free(text_buf);
        return ESP_ERR_INVALID_RESPONSE;
    }

    snprintf(message_id_buf,
             sizeof(message_id_buf),
             "%" PRId64,
             cap_im_wechat_int64_value(cJSON_GetObjectItemCaseSensitive(msg, "message_id"),
                                       cap_im_wechat_now_ms()));
    if (cap_im_wechat_dedup_check_and_record(message_id_buf)) {
        free(text_buf);
        return ESP_OK;
    }

    esp_err_t context_err = cap_im_wechat_context_remember(chat_id, context_token);
    if (context_err != ESP_OK) { free(text_buf); return context_err; }

    item_list = cap_im_wechat_require_array(msg, "item_list");
    if (!item_list) {
        free(text_buf);
        return ESP_OK;
    }

    item_count = cJSON_GetArraySize(item_list);
    size_t attachments = 0;
    for (i = 0; i < item_count; i++) {
        cJSON *entry = cJSON_GetArrayItem(item_list, i);
        int type = cap_im_wechat_int_value(cJSON_GetObjectItemCaseSensitive(entry, "type"), 0);
        if (type >= 2 && type <= 5 && ++attachments > CAP_IM_WECHAT_ATTACHMENTS_MAX) {
            free(text_buf); return ESP_ERR_INVALID_SIZE;
        }
    }
    for (i = 0; i < item_count; i++) {
        int type;
        const char *text = NULL;

        item = cJSON_GetArrayItem(item_list, i);
        if (!cJSON_IsObject(item)) {
            continue;
        }

        type = cap_im_wechat_int_value(cJSON_GetObjectItemCaseSensitive(item, "type"), 0);
        if (type == 1) {
            cJSON *text_item = cap_im_wechat_require_object(item, "text_item");
            if (text_item) {
                text = cap_im_wechat_string_value(
                           cJSON_GetObjectItemCaseSensitive(text_item, "text"));
            }
            cap_im_wechat_append_text(text_buf, CAP_IM_WECHAT_MAX_MSG_LEN + 1, text);
        } else if (type == 2 || type == 3 || type == 4 || type == 5) {
            esp_err_t err = cap_im_wechat_process_media_item(item, chat_id, from_user_id, message_id_buf, i);
            if (err != ESP_OK) { free(text_buf); return err; }
        }
    }

    {
        esp_err_t err = cap_im_wechat_publish_inbound_text(chat_id,
                                                           from_user_id ? from_user_id : chat_id,
                                                           message_id_buf,
                                                           text_buf);
        free(text_buf);
        return err;
    }
}

static esp_err_t cap_im_wechat_poll_once(void)
{
    cJSON *root = NULL, *msgs = NULL, *msg = NULL;
    claw_im_wechat_api_handle_t api = NULL;
    esp_err_t err = cap_im_wechat_api_snapshot(NULL, &api, NULL);
    if (err == ESP_OK) err = claw_im_wechat_api_poll(api, s_wechat.sync_buf, s_wechat.poll_timeout_ms, NULL, &root);
    claw_im_wechat_api_delete(api);
    if (err != ESP_OK) return err;
    int i, msg_count;

    if (!cap_im_wechat_json_has_success_code(root)) {
        ESP_LOGW(TAG, "wechat getupdates rejected");
        cJSON_Delete(root);
        return ESP_FAIL;
    }

    s_wechat.poll_timeout_ms =
        cap_im_wechat_int_value(cJSON_GetObjectItemCaseSensitive(root,
                                                                 "longpolling_timeout_ms"),
                                CAP_IM_WECHAT_POLL_TIMEOUT_MS);
    if (s_wechat.poll_timeout_ms <= 0 || s_wechat.poll_timeout_ms > CLAW_IM_WECHAT_HTTP_MAX_TIMEOUT_MS - 5000) {
        s_wechat.poll_timeout_ms = CAP_IM_WECHAT_POLL_TIMEOUT_MS;
    }

    {
        const char *next_sync =
            cap_im_wechat_string_value(cJSON_GetObjectItemCaseSensitive(root,
                                                                        "get_updates_buf"));
        if (next_sync) {
            if (strlen(next_sync) > CLAW_IM_WECHAT_CURSOR_BYTES) { cJSON_Delete(root); return ESP_ERR_INVALID_SIZE; }
            char *dup = strdup(next_sync);

            if (!dup) {
                cJSON_Delete(root);
                return ESP_ERR_NO_MEM;
            }
            free(s_wechat.sync_buf);
            s_wechat.sync_buf = dup;
        }
    }

    msgs = cap_im_wechat_require_array(root, "msgs");
    if (!msgs) {
        cJSON_Delete(root);
        return ESP_OK;
    }

    msg_count = cJSON_GetArraySize(msgs);
    for (i = 0; i < msg_count; i++) {
        msg = cJSON_GetArrayItem(msgs, i);
        cap_im_wechat_process_message(msg);
    }

    cJSON_Delete(root);
    return ESP_OK;
}

static void cap_im_wechat_poll_task(void *arg)
{
    (void)arg;

    while (!s_wechat.stop_requested) {
        if (!s_wechat.configured) {
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        if (cap_im_wechat_poll_once() != ESP_OK) {
            ESP_LOGW(TAG, "WeChat polling failed, retrying");
            vTaskDelay(pdMS_TO_TICKS(CAP_IM_WECHAT_RETRY_DELAY_MS));
        }
    }

    s_wechat.poll_task = NULL;
    claw_task_delete(NULL);
}

static esp_err_t cap_im_wechat_gateway_send_message(
    const claw_im_gateway_message_t *request,
    void *user_ctx)
{
    const char *message = request->message;
    cap_im_wechat_stage_send_mode_t stage_mode;

    (void)user_ctx;
    stage_mode = cap_im_wechat_stage_send_mode_for_event(request->chat_id,
                                                         request->event_type);
    if (stage_mode == CAP_IM_WECHAT_STAGE_SKIP) {
        ESP_LOGI(TAG,
                 "skip agent_stage text for chat=%s after %d consecutive stage messages",
                 request->chat_id,
                 CAP_IM_WECHAT_STAGE_LIMIT);
        return ESP_OK;
    }

    if (stage_mode == CAP_IM_WECHAT_STAGE_SEND_LIMIT_NOTICE) {
        message =
            "Due to Weixin's limitation of supporting only up to 10 output messages, any subsequent step messages will be ignored.";
    }
    claw_im_wechat_api_handle_t api = NULL; char *context = NULL;
    esp_err_t err = cap_im_wechat_api_snapshot(request->chat_id, &api, &context);
    claw_im_gateway_message_t effective = *request; effective.message = message;
    if (err == ESP_OK) err = claw_im_wechat_api_send_text(api, &effective, context);
    free(context); claw_im_wechat_api_delete(api); return err;
}

static esp_err_t cap_im_wechat_gateway_send_image(
    const claw_im_gateway_media_t *media,
    void *user_ctx)
{
    (void)user_ctx;
    claw_im_wechat_api_handle_t api = NULL; char *context = NULL;
    esp_err_t err = cap_im_wechat_api_snapshot(media->chat_id, &api, &context);
    if (err == ESP_OK) err = claw_im_wechat_api_send_image(api, media, context);
    free(context); claw_im_wechat_api_delete(api); return err;
}

static bool cap_im_wechat_gateway_ready(void *user_ctx)
{
    claw_cap_state_t state;
    return claw_cap_get_group_state(user_ctx, &state) == ESP_OK && state == CLAW_CAP_STATE_STARTED;
}

static const claw_im_gateway_platform_ops_t s_wechat_gateway_ops = {
    .is_ready = cap_im_wechat_gateway_ready,
    .send_message = cap_im_wechat_gateway_send_message,
    .send_image = cap_im_wechat_gateway_send_image,
};

static esp_err_t cap_im_wechat_gateway_init(void)
{
    esp_err_t err = cap_im_wechat_lock();
    if (err == ESP_OK) cap_im_wechat_unlock();
    return err;
}

static esp_err_t cap_im_wechat_start_backend(void)
{
    BaseType_t ok;

    ESP_RETURN_ON_ERROR(cap_im_wechat_ensure_state(), TAG, "alloc state failed");

    if (s_wechat.poll_task) {
        return ESP_OK;
    }

    s_wechat.stop_requested = false;
    ok = claw_task_create(&(claw_task_config_t){
                              .name = "wechat_poll",
                              .stack_size = 6144,
                              .priority = 5,
                              .core_id = tskNO_AFFINITY,
                              .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM,
                          },
                          cap_im_wechat_poll_task,
                          NULL,
                          &s_wechat.poll_task);
    if (ok != pdPASS) {
        s_wechat.poll_task = NULL;
        return ESP_FAIL;
    }

    return ESP_OK;
}

static esp_err_t cap_im_wechat_stop_backend(void)
{
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(5000);

    if (!s_wechat_state) {
        return ESP_OK;
    }

    s_wechat.stop_requested = true;
    while (s_wechat.poll_task && xTaskGetTickCount() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    if (s_wechat.poll_task) {
        return ESP_ERR_TIMEOUT;
    }

    cap_im_wechat_free_state();
    return ESP_OK;
}

static esp_err_t cap_im_wechat_gateway_start(void)
{
    esp_err_t err;
    err = claw_im_gateway_set_platform_enabled(s_gateway, "wechat", true);
    if (err != ESP_OK) return err;
    err = cap_im_wechat_start_backend();
    if (err != ESP_OK) {
        (void)claw_im_gateway_set_platform_enabled(s_gateway, "wechat", false);
    }
    return err;
}
static esp_err_t cap_im_wechat_gateway_stop(void)
{
    esp_err_t err;
    err = claw_im_gateway_drain_platform(s_gateway, "wechat", 5000);
    if (err != ESP_OK) return err;
    return cap_im_wechat_stop_backend();
}

static const claw_cap_descriptor_t s_wechat_descriptors[] = {
    {
        .id = "wechat_gateway",
        .name = "wechat_gateway",
        .family = "im",
        .description = "WeChat long-poll gateway event source.",
        .kind = CLAW_CAP_KIND_EVENT_SOURCE,
        .cap_flags = CLAW_CAP_FLAG_EMITS_EVENTS |
        CLAW_CAP_FLAG_SUPPORTS_LIFECYCLE,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{}}",
        .init = cap_im_wechat_gateway_init,
        .start = cap_im_wechat_gateway_start,
        .stop = cap_im_wechat_gateway_stop,
    },
};

static const claw_cap_group_t s_wechat_group = {
    .group_id = "cap_im_wechat",
    .descriptors = s_wechat_descriptors,
    .descriptor_count = sizeof(s_wechat_descriptors) / sizeof(s_wechat_descriptors[0]),
};

esp_err_t cap_im_wechat_register_group(claw_im_gateway_handle_t gateway)
{
    if (!gateway || (s_gateway && s_gateway != gateway)) return ESP_ERR_INVALID_STATE;
    s_gateway = gateway;
    esp_err_t err;
    err = claw_im_gateway_register_platform(gateway, &(claw_im_gateway_platform_config_t) {
        .channel = "wechat", .ops = &s_wechat_gateway_ops, .user_ctx = (void *)s_wechat_group.group_id,
    });
    if (err != ESP_OK) return err;
    return claw_cap_group_exists(s_wechat_group.group_id) ? ESP_OK : claw_cap_register_group(&s_wechat_group);
}

esp_err_t cap_im_wechat_set_client_config(const cap_im_wechat_client_config_t *config)
{
    if (!config || !config->token || !config->base_url) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(cap_im_wechat_ensure_state(), TAG, "alloc state failed");

    if (config->account_id && strlen(config->account_id) >= sizeof(s_wechat.account_id)) return ESP_ERR_INVALID_SIZE;
    claw_im_wechat_api_handle_t checked = NULL;
    esp_err_t err = claw_im_wechat_api_create(&(claw_im_wechat_api_config_t){
        .token = config->token, .base_url = config->base_url, .cdn_base_url = config->cdn_base_url,
        .app_id = config->app_id, .client_version = config->client_version, .route_tag = config->route_tag}, &checked);
    claw_im_wechat_api_delete(checked);
    if (err != ESP_OK) return err;
    err = cap_im_wechat_lock();
    if (err != ESP_OK) return err;
    strlcpy(s_wechat.token, config->token, sizeof(s_wechat.token));
    strlcpy(s_wechat.base_url,
            config->base_url[0] ? config->base_url : CAP_IM_WECHAT_DEFAULT_BASE_URL,
            sizeof(s_wechat.base_url));
    strlcpy(s_wechat.cdn_base_url,
            (config->cdn_base_url && config->cdn_base_url[0]) ? config->cdn_base_url :
            CAP_IM_WECHAT_DEFAULT_CDN_BASE_URL,
            sizeof(s_wechat.cdn_base_url));
    strlcpy(s_wechat.account_id,
            (config->account_id && config->account_id[0]) ? config->account_id : "default",
            sizeof(s_wechat.account_id));
    strlcpy(s_wechat.app_id,
            (config->app_id && config->app_id[0]) ? config->app_id :
            CAP_IM_WECHAT_DEFAULT_APP_ID,
            sizeof(s_wechat.app_id));
    strlcpy(s_wechat.client_version,
            (config->client_version && config->client_version[0]) ? config->client_version :
            CAP_IM_WECHAT_DEFAULT_CLIENT_VERSION,
            sizeof(s_wechat.client_version));
    strlcpy(s_wechat.route_tag,
            (config->route_tag && config->route_tag[0]) ? config->route_tag : "",
            sizeof(s_wechat.route_tag));
    s_wechat.configured = s_wechat.token[0] && s_wechat.base_url[0];
    cap_im_wechat_unlock();
    return ESP_OK;
}

esp_err_t cap_im_wechat_set_attachment_config(
    const cap_im_wechat_attachment_config_t *config)
{
    if (!config || !config->storage_root_dir) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(cap_im_wechat_ensure_state(), TAG, "alloc state failed");

    strlcpy(s_wechat.attachment_root_dir,
            config->storage_root_dir,
            sizeof(s_wechat.attachment_root_dir));
    s_wechat.max_inbound_file_bytes = config->max_inbound_file_bytes;
    s_wechat.enable_inbound_attachments = config->enable_inbound_attachments;
    return ESP_OK;
}

esp_err_t cap_im_wechat_start(void)
{
    return cap_im_wechat_gateway_start();
}

esp_err_t cap_im_wechat_stop(void)
{
    return cap_im_wechat_gateway_stop();
}
