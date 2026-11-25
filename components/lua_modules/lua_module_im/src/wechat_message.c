/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_internal.h"
#include "wechat_cipher.h"
#include "claw_http_policy.h"
#include "claw_json.h"
#include "mbedtls/base64.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WECHAT_MAX_ITEMS 64
#define WECHAT_DOWNLOAD_PARAM_BYTES 512
#define WECHAT_SAFE_JSON_ID UINT64_C(9007199254740991)
esp_err_t wechat_member(const cJSON *root, const char *name, const cJSON **out)
{
    *out = NULL;
    if (!cJSON_IsObject(root)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, root) {
        if (item->string && !strcmp(item->string, name)) {
            if (*out) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            *out = item;
        }
    }
    return ESP_OK;
}

esp_err_t wechat_string(const cJSON *root, const char *name, size_t max, bool required, const char **out)
{
    *out = NULL;
    const cJSON *value = NULL;
    esp_err_t err = wechat_member(root, name, &value);
    if (err != ESP_OK) {
        return err;
    }
    if (!value || (!required && cJSON_IsNull(value))) {
        return required ? ESP_ERR_INVALID_RESPONSE : ESP_OK;
    }
    const char *text = cJSON_GetStringValue(value);
    if (!text || !wechat_api_text_valid(text, max, !required)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out = text;
    return ESP_OK;
}

void wechat_message_delete(wechat_message_t *m)
{
    if (!m) {
        return;
    }
    cJSON_Delete(m->root);
    free(m->text);
    free(m);
}

static esp_err_t message_id(const cJSON *root, char *out, size_t size)
{
    const cJSON *value = NULL;
    esp_err_t err = wechat_member(root, "message_id", &value);
    if (err != ESP_OK) {
        return err;
    }
    if (cJSON_IsString(value) && wechat_api_text_valid(value->valuestring, size - 1, false)) {
        strcpy(out, value->valuestring);
        return ESP_OK;
    }
    if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) || value->valuedouble < 0 ||
            value->valuedouble > (double)WECHAT_SAFE_JSON_ID || floor(value->valuedouble) != value->valuedouble) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    snprintf(out, size, "%" PRIu64, (uint64_t)value->valuedouble);
    return ESP_OK;
}

static esp_err_t key(const cJSON *part, const cJSON *media, bool image, char *out, size_t size)
{
    const char *hex = NULL, *base64 = NULL;
    esp_err_t err = image ? wechat_string(part, "aeskey", 32, false, &hex) : ESP_OK;
    if (err == ESP_OK) {
        err = wechat_string(media, "aes_key", 44, false, &base64);
    }
    unsigned char decoded[16];
    if (err == ESP_OK && hex && *hex) {
        err = claw_im_wechat_key_decode_hex(hex, strlen(hex), decoded);
        size_t used = 0;
        if (err == ESP_OK && mbedtls_base64_encode((unsigned char *)out, size, &used, decoded, sizeof(decoded))) {
            err = ESP_FAIL;
        }
        if (err == ESP_OK) {
            out[used] = 0;
        }
    } else if (err == ESP_OK && base64 && *base64) {
        err = claw_im_wechat_key_decode(base64, decoded);
        if (err == ESP_OK) {
            strcpy(out, base64);
        }
    }
    memset(decoded, 0, sizeof(decoded));
    return err;
}

static esp_err_t attachment(const cJSON *item, int type, unsigned ordinal, wechat_attachment_t *out)
{
    static const char *parts[] = {"image_item", "voice_item", "file_item", "video_item"};
    static const char *kinds[] = {"image", "voice", "file", "video"};
    static const char *mimes[] = {"image/jpeg", "audio/silk", "application/octet-stream", "video/mp4"};
    static const char *names[] = {"image.jpg", "voice.silk", "file.bin", "video.mp4"};
    const cJSON *part = NULL, *media = NULL;
    esp_err_t err = wechat_member(item, parts[type - 2], &part);
    if (err == ESP_OK) {
        err = wechat_member(part, "media", &media);
    }
    if (err == ESP_OK) {
        err = wechat_string(media, "full_url", CLAW_IM_WECHAT_HTTP_URL_BYTES - 1, false, &out->url);
    }
    if (err == ESP_OK && out->url && *out->url &&
            (strncmp(out->url, "https://", 8) || !claw_http_url_allowed(out->url, "*"))) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err == ESP_OK) {
        err = wechat_string(media, "encrypt_query_param", WECHAT_DOWNLOAD_PARAM_BYTES, false, &out->param);
    }
    if (err == ESP_OK && (!out->url || !*out->url) && (!out->param || !*out->param)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err == ESP_OK) {
        err = key(part, media, type == 2, out->key, sizeof(out->key));
    }
    if (err == ESP_OK && type == 4) {
        err = wechat_string(part, "file_name", CLAW_IM_PATH_BYTES - 1, false, &out->name);
    }
    if (!out->name || !*out->name) {
        out->name = names[type - 2];
    }
    out->kind = kinds[type - 2];
    out->mime = mimes[type - 2];
    out->ordinal = ordinal;
    return err;
}

static esp_err_t item_text(const cJSON *item, const char **out, int *type)
{
    *out = NULL;
    const cJSON *value = NULL;
    esp_err_t err = wechat_member(item, "type", &value);
    if (err != ESP_OK) {
        return err;
    }
    if (!cJSON_IsNumber(value) || value->valuedouble < 1 || value->valuedouble > 5 ||
            floor(value->valuedouble) != value->valuedouble) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *type = (int)value->valuedouble;
    if (*type != 1) {
        return ESP_OK;
    }
    const cJSON *part = NULL;
    err = wechat_member(item, "text_item", &part);
    return err == ESP_OK ? wechat_string(part, "text", CLAW_IM_TEXT_BYTES, false, out) : err;
}

esp_err_t wechat_message_parse(cJSON *root, wechat_message_t **out, const char **error_field)
{
    *out = NULL;
    if (error_field) {
        *error_field = NULL;
    }
    wechat_message_t *m = calloc(1, sizeof(*m));
    if (!m) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    m->root = root;
    const char *field = "from_user_id";
    esp_err_t err = wechat_string(root, "from_user_id", CLAW_IM_CHAT_BYTES - 1, true, &m->sender);
    const char *group = NULL;
    if (err == ESP_OK) {
        field = "group_id";
        err = wechat_string(root, "group_id", CLAW_IM_CHAT_BYTES - 1, false, &group);
    }
    m->chat = group && *group ? group : m->sender;
    if (err == ESP_OK) {
        field = "context_token";
        err = wechat_string(root, "context_token", CLAW_IM_WECHAT_CONTEXT_BYTES, false, &m->context);
    }
    if (err == ESP_OK) {
        field = "message_id";
        err = message_id(root, m->id, sizeof(m->id));
    }
    const cJSON *items = NULL, *item = NULL;
    if (err == ESP_OK) {
        field = "item_list";
        err = wechat_member(root, "item_list", &items);
    }
    if (err == ESP_OK && (!cJSON_IsArray(items) || cJSON_GetArraySize(items) > WECHAT_MAX_ITEMS)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    size_t text_size = 0;
    unsigned ordinal = 0;
    if (err == ESP_OK) {
        cJSON_ArrayForEach(item, items) {
            const char *text = NULL;
            int type = 0;
            field = "item_list[].type/text_item";
            err = item_text(item, &text, &type);
            if (err != ESP_OK) {
                break;
            }
            if (text && *text) {
                text_size += strlen(text) + (text_size ? 1 : 0);
            }
            if (text_size > CLAW_IM_TEXT_BYTES) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            if (type >= 2) {
                field = "item_list[].attachment";
                if (m->attachment_count == WECHAT_MAX_ATTACHMENTS) {
                    err = ESP_ERR_INVALID_SIZE;
                    break;
                }
                err = attachment(item, type, ordinal, &m->attachments[m->attachment_count++]);
                if (err != ESP_OK) {
                    break;
                }
            }
            ordinal++;
        }
    }
    if (err == ESP_OK && !(m->text = malloc(text_size + 1))) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        size_t used = 0;
        cJSON_ArrayForEach(item, items) {
            const char *text = NULL;
            int type = 0;
            (void)item_text(item, &text, &type); // Same immutable, completely validated tree.
            if (text && *text) {
                if (used) {
                    m->text[used++] = '\n';
                }
                size_t size = strlen(text);
                memcpy(m->text + used, text, size);
                used += size;
            }
        }
        m->text[used] = 0;
        *out = m;
    } else {
        if (error_field) {
            *error_field = field;
        }
        wechat_message_delete(m);
    }
    return err;
}
