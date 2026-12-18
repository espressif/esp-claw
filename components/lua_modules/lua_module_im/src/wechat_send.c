/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_api_internal.h"
#include "wechat_upload.h"
#include "claw_utils_string.h"
#include "esp_random.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
esp_err_t wechat_api_message(const char *chat, const char *context, cJSON **out, cJSON **item)
{
    *out = *item = NULL;
    cJSON *root = cJSON_CreateObject(), *msg = root ? cJSON_AddObjectToObject(root, "msg") : NULL;
    char client_id[32];
    snprintf(client_id, sizeof(client_id), "wx-%08" PRIx32 "%08" PRIx32 "%08" PRIx32, esp_random(), esp_random(),
             esp_random());
    bool ok = msg && cJSON_AddStringToObject(msg, "from_user_id", "") &&
              cJSON_AddStringToObject(msg, "to_user_id", chat) &&
              cJSON_AddStringToObject(msg, "client_id", client_id) && cJSON_AddNumberToObject(msg, "message_type", 2) &&
              cJSON_AddNumberToObject(msg, "message_state", 2) &&
              (!context || !*context || cJSON_AddStringToObject(msg, "context_token", context));
    cJSON *list = ok ? cJSON_AddArrayToObject(msg, "item_list") : NULL;
    *item = list ? cJSON_CreateObject() : NULL;
    if (!*item || !cJSON_AddItemToArray(list, *item)) {
        cJSON_Delete(*item);
        *item = NULL;
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = wechat_api_add_base(root);
    if (err != ESP_OK) {
        cJSON_Delete(root);
        *item = NULL;
        return err;
    }
    *out = root;
    return ESP_OK;
}

esp_err_t wechat_api_submit(claw_im_wechat_api_handle_t h, cJSON *body, const claw_im_gateway_control_t *control)
{
    cJSON *response = NULL;
    esp_err_t err = wechat_api_post(h, "ilink/bot/sendmessage", body, WECHAT_API_MS, false, control, &response);
    cJSON_Delete(response);
    return err;
}

static esp_err_t send_text(claw_im_wechat_api_handle_t h, const char *chat, const char *text, const char *context,
                           const claw_im_gateway_control_t *control)
{
    size_t length = strlen(text), offset = 0;
    while (offset < length) {
        esp_err_t err = claw_im_gateway_check_control(control);
        if (err != ESP_OK) {
            return err;
        }
        size_t n = length - offset;
        if (n > WECHAT_TEXT_CHUNK_BYTES) {
            n = claw_utils_utf8_prefix_len(text + offset, WECHAT_TEXT_CHUNK_BYTES);
        }
        if (!n) {
            return ESP_ERR_INVALID_ARG;
        }
        char *chunk = malloc(n + 1);
        if (!chunk) {
            return ESP_ERR_NO_MEM;
        }
        memcpy(chunk, text + offset, n);
        chunk[n] = 0;
        cJSON *body = NULL, *item = NULL;
        err = wechat_api_message(chat, context, &body, &item);
        cJSON *text_item = err == ESP_OK && cJSON_AddNumberToObject(item, "type", 1)
                           ? cJSON_AddObjectToObject(item, "text_item")
                           : NULL;
        if (!text_item || !cJSON_AddStringToObject(text_item, "text", chunk)) {
            err = ESP_ERR_NO_MEM;
        }
        if (err == ESP_OK) {
            err = wechat_api_submit(h, body, control);
        }
        cJSON_Delete(body);
        free(chunk);
        if (err != ESP_OK) {
            return err;
        }
        offset += n;
    }
    return ESP_OK;
}

static bool routing_valid(const char *chat, const char *context)
{
    return wechat_api_text_valid(chat, CLAW_IM_CHAT_BYTES - 1, false) &&
           wechat_api_text_valid(context, CLAW_IM_WECHAT_CONTEXT_BYTES, true);
}

esp_err_t claw_im_wechat_api_send_text(claw_im_wechat_api_handle_t h, const claw_im_gateway_message_t *m,
                                       const char *context)
{
    if (!h || !m || !routing_valid(m->chat_id, context) ||
            !wechat_api_text_valid(m->message, CLAW_IM_TEXT_BYTES, false)) {
        return ESP_ERR_INVALID_ARG;
    }
    wechat_api_control_t control;
    wechat_api_control_init(&control, h, m->control, WECHAT_SEND_MS);
    return send_text(h, m->chat_id, m->message, context, &control.control);
}

static esp_err_t upload_url(claw_im_wechat_api_handle_t h, const char *chat, const claw_im_wechat_upload_info_t *info,
                            const claw_im_gateway_control_t *control, char **out)
{
    *out = NULL;
    cJSON *body = cJSON_CreateObject(), *response = NULL;
    esp_err_t err = body && cJSON_AddStringToObject(body, "filekey", info->filekey_hex) &&
                    cJSON_AddNumberToObject(body, "media_type", 1) &&
                    cJSON_AddStringToObject(body, "to_user_id", chat) &&
                    cJSON_AddNumberToObject(body, "rawsize", info->plaintext_bytes) &&
                    cJSON_AddStringToObject(body, "rawfilemd5", info->md5_hex) &&
                    cJSON_AddNumberToObject(body, "filesize", info->ciphertext_bytes) &&
                    cJSON_AddBoolToObject(body, "no_need_thumb", true) &&
                    cJSON_AddStringToObject(body, "aeskey", info->aes_key_hex)
                    ? ESP_OK
                    : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = wechat_api_add_base(body);
    }
    if (err == ESP_OK) {
        err = wechat_api_post(h, "ilink/bot/getuploadurl", body, WECHAT_API_MS, false, control, &response);
    }
    if (err == ESP_OK) {
        const cJSON *full_item = cJSON_GetObjectItemCaseSensitive(response, "upload_full_url");
        const cJSON *param_item = cJSON_GetObjectItemCaseSensitive(response, "upload_param");
        const char *full = cJSON_GetStringValue(full_item), *param = cJSON_GetStringValue(param_item);
        if ((full_item && !cJSON_IsNull(full_item) && !full) || (param_item && !cJSON_IsNull(param_item) && !param)) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else if (full && *full) {
            size_t size = strnlen(full, CLAW_IM_WECHAT_HTTP_URL_BYTES);
            if (size == CLAW_IM_WECHAT_HTTP_URL_BYTES) {
                err = ESP_ERR_INVALID_SIZE;
            } else if (!(*out = malloc(size + 1))) {
                err = ESP_ERR_NO_MEM;
            } else {
                memcpy(*out, full, size + 1);
            }
        } else if (param && *param && strlen(param) < CLAW_IM_WECHAT_HTTP_URL_BYTES) {
            char *encoded = wechat_api_urlencode(param);
            if (!encoded) {
                err = ESP_ERR_NO_MEM;
            } else if (!(*out = claw_utils_string_dup_printf("%s/upload?encrypted_query_param=%s&filekey=%s", h->cdn,
                                                             encoded, info->filekey_hex))) {
                err = ESP_ERR_NO_MEM;
            }
            free(encoded);
        } else {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (err == ESP_OK && strlen(*out) >= CLAW_IM_WECHAT_HTTP_URL_BYTES) {
        err = ESP_ERR_INVALID_SIZE;
    }
    if (err != ESP_OK) {
        free(*out);
        *out = NULL;
    }
    cJSON_Delete(body);
    cJSON_Delete(response);
    return err;
}

static esp_err_t image_message(claw_im_wechat_api_handle_t h, const char *chat, const char *context,
                               const claw_im_wechat_upload_info_t *info, const char *param,
                               const claw_im_gateway_control_t *control)
{
    cJSON *body = NULL, *item = NULL;
    esp_err_t err = wechat_api_message(chat, context, &body, &item);
    cJSON *image =
        err == ESP_OK && cJSON_AddNumberToObject(item, "type", 2) ? cJSON_AddObjectToObject(item, "image_item") : NULL;
    cJSON *media = image && cJSON_AddNumberToObject(image, "mid_size", info->ciphertext_bytes)
                   ? cJSON_AddObjectToObject(image, "media")
                   : NULL;
    if (!media || !cJSON_AddStringToObject(media, "encrypt_query_param", param) ||
            !cJSON_AddStringToObject(media, "aes_key", info->aes_key_base64) ||
            !cJSON_AddNumberToObject(media, "encrypt_type", 1)) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        err = wechat_api_submit(h, body, control);
    }
    cJSON_Delete(body);
    return err;
}

esp_err_t claw_im_wechat_api_send_image(claw_im_wechat_api_handle_t h, const claw_im_gateway_media_t *m,
                                        const char *context)
{
    if (!h || !m || !routing_valid(m->chat_id, context) || !m->path || !*m->path ||
            strnlen(m->path, CLAW_IM_PATH_BYTES) == CLAW_IM_PATH_BYTES ||
            !wechat_api_text_valid(m->caption, CLAW_IM_TEXT_BYTES, true)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!h->token[0]) {
        return ESP_ERR_INVALID_STATE;
    }
    wechat_api_control_t control;
    wechat_api_control_init(&control, h, m->control, WECHAT_SEND_MS);
    claw_im_wechat_upload_handle_t upload = NULL;
    esp_err_t err = claw_im_wechat_upload_create(
    &(claw_im_wechat_upload_config_t) {
        .path = m->path, .control = &control.control
    }, &upload);
    const claw_im_wechat_upload_info_t *info = claw_im_wechat_upload_get_info(upload);
    char *url = NULL, *param = NULL;
    if (err == ESP_OK) {
        err = upload_url(h, m->chat_id, info, &control.control, &url);
    }
    if (err == ESP_OK) {
        err = claw_im_wechat_upload_send(upload, url, &param);
    }
    if (err == ESP_OK) {
        err = image_message(h, m->chat_id, context, info, param, &control.control);
    }
    if (err == ESP_OK && m->caption && *m->caption) {
        err = send_text(h, m->chat_id, m->caption, context, &control.control);
    }
    free(url);
    free(param);
    claw_im_wechat_upload_delete(upload);
    return err;
}
