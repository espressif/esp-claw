/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// QQ token cache and one-shot API calls; upload base64 is streamed rather than copied as a whole file.
#include "qq_internal.h"
#include "claw_utils_string.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#define QQ_TOKEN_MAX_SECONDS (7 * 24 * 60 * 60)
#define QQ_BASE64_INPUT 3072
#define QQ_BASE64_OUTPUT (QQ_BASE64_INPUT / 3 * 4 + 1)

static bool ttl(cJSON *value, uint32_t *seconds)
{
    if (cJSON_IsNumber(value)) {
        if (!isfinite(value->valuedouble) || value->valuedouble < 1 || value->valuedouble > QQ_TOKEN_MAX_SECONDS ||
                floor(value->valuedouble) != value->valuedouble) {
            return false;
        }
        *seconds = (uint32_t)value->valuedouble;
        return true;
    }
    const char *s = cJSON_GetStringValue(value);
    if (!s || !*s) {
        return false;
    }
    unsigned n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || n > QQ_TOKEN_MAX_SECONDS / 10) {
            return false;
        }
        n = n * 10 + (unsigned)(*s - '0');
        if (n > QQ_TOKEN_MAX_SECONDS) {
            return false;
        }
    }
    *seconds = n;
    return n != 0;
}

esp_err_t qq_get_auth(claw_im_qq_handle_t h, const claw_im_gateway_control_t *control, char **out)
{
    *out = NULL;
    esp_err_t err;
    while (true) {
        if ((err = claw_im_gateway_check_control(control)) != ESP_OK) {
            return err;
        }
        if (xSemaphoreTake(h->auth_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            break;
        }
    }
    if (atomic_exchange(&h->refresh_token, false) || !h->token[0] || h->token_expires <= esp_timer_get_time()) {
        h->token[0] = 0;
        cJSON *body = cJSON_CreateObject(), *result = NULL;
        im_http_handle_t http = NULL;
        if (!body || !cJSON_AddStringToObject(body, "appId", h->app_id) ||
                !cJSON_AddStringToObject(body, "clientSecret", h->secret)) {
            err = ESP_ERR_NO_MEM;
        } else {
            err = im_http_create(
            &(im_http_config_t) {
                .url = QQ_TOKEN_URL, .method = HTTP_METHOD_POST, .control = control
            }, &http);
        }
        if (err == ESP_OK) {
            err = im_http_request(http, body, &result);
        }
        im_http_delete(http);
        cJSON_Delete(body);
        if (err == ESP_OK) {
            const char *token = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(result, "access_token"));
            uint32_t seconds;
            if (!token || !*token || strlen(token) >= sizeof(h->token) || strpbrk(token, "\r\n") ||
                    !ttl(cJSON_GetObjectItemCaseSensitive(result, "expires_in"), &seconds)) {
                err = ESP_ERR_INVALID_RESPONSE;
            } else {
                strcpy(h->token, token);
                unsigned margin = seconds / 10;
                if (margin > 60) {
                    margin = 60;
                }
                h->token_expires = esp_timer_get_time() + (int64_t)(seconds - margin) * 1000000;
            }
        }
        cJSON_Delete(result);
    }
    if (err == ESP_OK) {
        *out = claw_utils_string_dup_printf("QQBot %s", h->token);
        if (!*out) {
            err = ESP_ERR_NO_MEM;
        }
    }
    xSemaphoreGive(h->auth_mutex);
    return err;
}

static esp_err_t authorized(claw_im_qq_handle_t h, const char *url, esp_http_client_method_t method,
                            const claw_im_gateway_control_t *control, im_http_handle_t *out)
{
    char *auth = NULL;
    esp_err_t err = qq_get_auth(h, control, &auth);
    if (err == ESP_OK) {
        err = im_http_create(&(im_http_config_t) {
            .url = url, .method = method, .control = control
        }, out);
    }
    if (err == ESP_OK) {
        err = im_http_set_header(*out, "Authorization", auth);
    }
    free(auth);
    return err;
}

static void check_token(claw_im_qq_handle_t h, im_http_handle_t http, cJSON *root)
{
    int status = im_http_status(http);
    cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    cJSON *other = cJSON_GetObjectItemCaseSensitive(root, "err_code");
    if (status == 401 || status == 403 || (cJSON_IsNumber(code) && code->valuedouble == 11244) ||
            (cJSON_IsNumber(other) && other->valuedouble == 11244)) {
        atomic_store(&h->refresh_token, true);
    }
}

static esp_err_t check_api(cJSON **root)
{
    cJSON *code = cJSON_GetObjectItemCaseSensitive(*root, "code");
    cJSON *other = cJSON_GetObjectItemCaseSensitive(*root, "err_code");
    if ((code && (!cJSON_IsNumber(code) || code->valuedouble != 0)) ||
            (other && (!cJSON_IsNumber(other) || other->valuedouble != 0))) {
        cJSON_Delete(*root);
        *root = NULL;
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t qq_request(claw_im_qq_handle_t h, const char *url, const cJSON *body, const claw_im_gateway_control_t *parent,
                     cJSON **out)
{
    *out = NULL;
    qq_control_t control;
    qq_control_init(&control, h, parent, IM_HTTP_REQUEST_MS);
    im_http_handle_t http = NULL;
    esp_err_t err = authorized(h, url, body ? HTTP_METHOD_POST : HTTP_METHOD_GET, &control.control, &http);
    if (err == ESP_OK) {
        err = im_http_request(http, body, out);
    }
    check_token(h, http, *out);
    if (err == ESP_OK) {
        err = check_api(out);
    }
    im_http_delete(http);
    if (err != ESP_OK) {
        cJSON_Delete(*out);
        *out = NULL;
    }
    return err;
}

static esp_err_t chat_url(const char *chat, const char *suffix, char **out)
{
    *out = NULL;
    const char *id, *kind;
    if (!strncmp(chat, "c2c:", 4)) {
        id = chat + 4;
        kind = "users";
    } else if (!strncmp(chat, "group:", 6)) {
        id = chat + 6;
        kind = "groups";
    } else {
        return ESP_ERR_INVALID_ARG;
    }
    if (!*id) {
        return ESP_ERR_INVALID_ARG;
    }
    char *escaped = malloc(strlen(id) * 3 + 1);
    if (!escaped) {
        return ESP_ERR_NO_MEM;
    }
    size_t n = 0;
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)id; *p; ++p) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' ||
                *p == '-' || *p == '.' || *p == '~') {
            escaped[n++] = *p;
        } else {
            escaped[n++] = '%';
            escaped[n++] = hex[*p >> 4];
            escaped[n++] = hex[*p & 15];
        }
    }
    escaped[n] = 0;
    *out = claw_utils_string_dup_printf(QQ_API_BASE "/v2/%s/%s/%s", kind, escaped, suffix);
    free(escaped);
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}

static bool message_result(cJSON *result)
{
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(result, "id"));
    return id && *id;
}

static esp_err_t send_chunk(claw_im_qq_handle_t h, const char *url, const char *text,
                            const claw_im_gateway_control_t *control)
{
    cJSON *body = cJSON_CreateObject(), *result = NULL;
    esp_err_t err = ESP_OK;
    if (!body || !cJSON_AddNumberToObject(body, "msg_type", h->message_type)) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        cJSON *target = h->message_type == 2 ? cJSON_AddObjectToObject(body, "markdown") : body;
        if (!target || !cJSON_AddStringToObject(target, "content", text)) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        err = qq_request(h, url, body, control, &result);
    }
    if (err == ESP_OK && !message_result(result)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    cJSON_Delete(body);
    cJSON_Delete(result);
    return err;
}

esp_err_t qq_send_message(const claw_im_gateway_message_t *message, void *ctx)
{
    claw_im_qq_handle_t h = ctx;
    qq_control_t control;
    qq_control_init(&control, h, message->control, QQ_SEND_MS);
    char *url = NULL;
    esp_err_t err = chat_url(message->chat_id, "messages", &url);
    size_t offset = 0, length = strlen(message->message);
    while (err == ESP_OK && offset < length) {
        if ((err = claw_im_gateway_check_control(&control.control)) != ESP_OK) {
            break;
        }
        size_t bytes = length - offset;
        if (bytes > QQ_TEXT_BYTES) {
            bytes = claw_utils_utf8_prefix_len(message->message + offset, QQ_TEXT_BYTES);
        }
        if (!bytes) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        char *chunk = strndup(message->message + offset, bytes);
        err = chunk ? send_chunk(h, url, chunk, &control.control) : ESP_ERR_NO_MEM;
        free(chunk);
        offset += bytes;
    }
    free(url);
    return err;
}

typedef struct {
    FILE *file;
    im_http_handle_t http;
    char *url, *prefix;
    unsigned char raw[QQ_BASE64_INPUT], encoded[QQ_BASE64_OUTPUT];
} upload_t;
static esp_err_t upload_file(claw_im_qq_handle_t h, const claw_im_gateway_media_t *media, bool image,
                             const claw_im_gateway_control_t *control, cJSON **out)
{
    upload_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = chat_url(media->chat_id, "files", &u->url);
    size_t size = 0;
    if (err == ESP_OK) {
        u->file = fopen(media->path, "rb");
        if (!u->file) {
            err = errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        }
    }
    if (err == ESP_OK) {
        struct stat *st = malloc(sizeof(*st));
        if (!st) {
            err = ESP_ERR_NO_MEM;
        } else {
            if (fstat(fileno(u->file), st)) {
                err = ESP_FAIL;
            } else if (!S_ISREG(st->st_mode) || st->st_size <= 0 || st->st_size > CLAW_IM_ATTACHMENT_MAX_BYTES) {
                err = ESP_ERR_INVALID_SIZE;
            } else {
                size = (size_t)st->st_size;
            }
            free(st);
        }
    }
    if (err == ESP_OK) {
        cJSON *body = cJSON_CreateObject();
        const char *name = strrchr(media->path, '/');
        name = name ? name + 1 : media->path;
        if (!body || !cJSON_AddNumberToObject(body, "file_type", image ? 1 : 4) ||
                !cJSON_AddBoolToObject(body, "srv_send_msg", false) ||
                (!image && !cJSON_AddStringToObject(body, "file_name", name))) {
            err = ESP_ERR_NO_MEM;
        } else {
            u->prefix = cJSON_PrintUnformatted(body);
            if (!u->prefix) {
                err = ESP_ERR_NO_MEM;
            }
        }
        cJSON_Delete(body);
    }
    if (err == ESP_OK) {
        err = authorized(h, u->url, HTTP_METHOD_POST, control, &u->http);
    }
    if (err == ESP_OK) {
        err = im_http_set_header(u->http, "Content-Type", "application/json");
    }
    static const char field[] = ",\"file_data\":\"", end[] = "\"}";
    if (err == ESP_OK) {
        size_t prefix = strlen(u->prefix) - 1;
        err = im_http_open(u->http, prefix + sizeof(field) - 1 + ((size + 2) / 3) * 4 + sizeof(end) - 1);
        if (err == ESP_OK) {
            err = im_http_write(u->http, u->prefix, prefix);
        }
        if (err == ESP_OK) {
            err = im_http_write(u->http, field, sizeof(field) - 1);
        }
    }
    while (err == ESP_OK && size) {
        if ((err = claw_im_gateway_check_control(control)) != ESP_OK) {
            break;
        }
        size_t count = size > sizeof(u->raw) ? sizeof(u->raw) : size, encoded = 0;
        if (fread(u->raw, 1, count, u->file) != count) {
            err = ESP_FAIL;
            break;
        }
        if (mbedtls_base64_encode(u->encoded, sizeof(u->encoded), &encoded, u->raw, count)) {
            err = ESP_FAIL;
            break;
        }
        err = im_http_write(u->http, u->encoded, encoded);
        size -= count;
    }
    if (err == ESP_OK && (fgetc(u->file) != EOF || ferror(u->file))) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        err = im_http_write(u->http, end, sizeof(end) - 1);
    }
    if (err == ESP_OK) {
        err = im_http_read_json(u->http, out);
    }
    check_token(h, u->http, *out);
    if (err == ESP_OK) {
        err = check_api(out);
    }
    im_http_delete(u->http);
    if (u->file) {
        fclose(u->file);
    }
    free(u->url);
    free(u->prefix);
    free(u);
    return err;
}

static esp_err_t send_media(const claw_im_gateway_media_t *media, claw_im_qq_handle_t h, bool image)
{
    const char *caption = media->caption ? media->caption : "";
    const char *name = strrchr(media->path, '/');
    name = name ? name + 1 : media->path;
    char *content =
        image ? strdup(caption) : claw_utils_string_dup_printf("%s%sfilename: %s", caption, *caption ? "\n" : "", name);
    if (!content) {
        return ESP_ERR_NO_MEM;
    }
    if (strlen(content) > QQ_TEXT_BYTES) {
        free(content);
        return ESP_ERR_INVALID_SIZE;
    }
    qq_control_t control;
    qq_control_init(&control, h, media->control, QQ_SEND_MS);
    cJSON *uploaded = NULL, *body = NULL, *result = NULL;
    char *url = NULL;
    esp_err_t err = chat_url(media->chat_id, "messages", &url);
    if (err == ESP_OK) {
        err = upload_file(h, media, image, &control.control, &uploaded);
    }
    if (err == ESP_OK) {
        const char *info = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(uploaded, "file_info"));
        if (!info || !*info || strlen(info) > CLAW_IM_TEXT_BYTES) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else {
            body = cJSON_CreateObject();
            cJSON *part = body ? cJSON_AddObjectToObject(body, "media") : NULL;
            if (!part || !cJSON_AddStringToObject(part, "file_info", info) ||
                    !cJSON_AddNumberToObject(body, "msg_type", 7) ||
                    (*content && !cJSON_AddStringToObject(body, "content", content))) {
                err = ESP_ERR_NO_MEM;
            }
        }
    }
    if (err == ESP_OK) {
        err = qq_request(h, url, body, &control.control, &result);
    }
    if (err == ESP_OK && !message_result(result)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    cJSON_Delete(uploaded);
    cJSON_Delete(body);
    cJSON_Delete(result);
    free(url);
    free(content);
    return err;
}

esp_err_t qq_send_image(const claw_im_gateway_media_t *media, void *ctx)
{
    return send_media(media, ctx, true);
}

esp_err_t qq_send_file(const claw_im_gateway_media_t *media, void *ctx)
{
    return send_media(media, ctx, false);
}
