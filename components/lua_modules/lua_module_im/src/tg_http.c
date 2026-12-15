/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Telegram request validation, UTF-8 text chunks and streamed multipart formatting.
#include "tg_internal.h"
#include "im_http.h"
#include "claw_utils_string.h"
#include "esp_random.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#define TG_IO_BYTES IM_HTTP_IO_BYTES
#define TG_CAPTION_BYTES 1024
static esp_err_t create_request(claw_im_tg_handle_t h, const char *method, const claw_im_gateway_control_t *control,
                                im_http_handle_t *out)
{
    char *url = claw_utils_string_dup_printf(TG_API_BASE "/bot%s/%s", h->token, method);
    if (!url) {
        return ESP_ERR_NO_MEM;
    }
    const im_http_config_t config = {.url = url, .method = HTTP_METHOD_POST, .control = control};
    esp_err_t err = im_http_create(&config, out);
    free(url);
    return err;
}

static esp_err_t check_result(cJSON **root)
{
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(*root, "ok")) ||
            !cJSON_GetObjectItemCaseSensitive(*root, "result")) {
        cJSON_Delete(*root);
        *root = NULL;
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t tg_request(claw_im_tg_handle_t h, const char *method, const cJSON *body,
                     const claw_im_gateway_control_t *parent, cJSON **out)
{
    *out = NULL;
    tg_control_t control;
    tg_control_init(&control, h, parent, TG_REQUEST_MS);
    im_http_handle_t http = NULL;
    esp_err_t err = create_request(h, method, &control.control, &http);
    if (err == ESP_OK) {
        err = im_http_request(http, body, out);
    }
    if (err == ESP_OK) {
        err = check_result(out);
    }
    im_http_delete(http);
    if (err != ESP_OK) {
        cJSON_Delete(*out);
        *out = NULL;
    }
    return err;
}

static bool approval_keyboard(cJSON *body, const claw_im_gateway_message_t *message)
{
    cJSON *markup = cJSON_AddObjectToObject(body, "reply_markup");
    cJSON *keys = markup ? cJSON_AddArrayToObject(markup, "inline_keyboard") : NULL;
    cJSON *row = cJSON_CreateArray();
    if (!keys || !row || !cJSON_AddItemToArray(keys, row)) {
        cJSON_Delete(row);
        return false;
    }
    for (unsigned i = 0; i < 2; ++i) {
        char data[CLAW_IM_APPROVAL_BYTES];
        claw_im_approval_button(message, i == 0, data);
        cJSON *button = cJSON_CreateObject();
        if (!button || !cJSON_AddItemToArray(row, button)) {
            cJSON_Delete(button);
            return false;
        }
        if (!cJSON_AddStringToObject(button, "text", i ? "拒绝" : "允许一次") ||
                !cJSON_AddStringToObject(button, "callback_data", data)) {
            return false;
        }
    }
    return true;
}

esp_err_t tg_send_message(const claw_im_gateway_message_t *message, void *ctx)
{
    tg_control_t control;
    tg_control_init(&control, ctx, message->control, TG_SEND_MS);
    size_t length = strlen(message->message), offset = 0;
    while (offset < length) {
        esp_err_t err = claw_im_gateway_check_control(&control.control);
        if (err != ESP_OK) {
            return err;
        }
        size_t size = length - offset;
        if (size > TG_TEXT_CHUNK_BYTES) {
            size = claw_utils_utf8_prefix_len(message->message + offset, TG_TEXT_CHUNK_BYTES);
        }
        if (!size) {
            return ESP_ERR_INVALID_ARG;
        }
        char *chunk = strndup(message->message + offset, size);
        cJSON *body = cJSON_CreateObject(), *result = NULL;
        if (!chunk || !body || !cJSON_AddStringToObject(body, "chat_id", message->chat_id) ||
                !cJSON_AddStringToObject(body, "text", chunk) ||
                (message->approval_request && !approval_keyboard(body, message))) {
            err = ESP_ERR_NO_MEM;
        } else {
            err = tg_request(ctx, "sendMessage", body, &control.control, &result);
        }
        free(chunk);
        cJSON_Delete(body);
        cJSON_Delete(result);
        if (err != ESP_OK) {
            return err;    // Earlier chunks may already be delivered; never retry the whole send.
        }
        offset += size;
    }
    return ESP_OK;
}

static const char *mime(const char *path, bool image)
{
    const char *ext = strrchr(path, '.');
    if (ext) {
        if (!strcasecmp(ext, ".png")) {
            return "image/png";
        }
        if (!strcasecmp(ext, ".gif")) {
            return "image/gif";
        }
        if (!strcasecmp(ext, ".webp")) {
            return "image/webp";
        }
        if (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg")) {
            return "image/jpeg";
        }
        if (!strcasecmp(ext, ".pdf")) {
            return "application/pdf";
        }
        if (!strcasecmp(ext, ".txt")) {
            return "text/plain";
        }
        if (!strcasecmp(ext, ".json")) {
            return "application/json";
        }
    }
    return image ? "image/jpeg" : "application/octet-stream";
}

typedef struct {
    tg_control_t limit;
    im_http_handle_t http;
    FILE *file;
    char *prefix, *suffix, *io;
} upload_t;
static void destroy(upload_t *t)
{
    if (!t) {
        return;
    }
    im_http_delete(t->http);
    if (t->file) {
        fclose(t->file);
    }
    free(t->prefix);
    free(t->suffix);
    free(t->io);
    free(t);
}

static esp_err_t upload(upload_t *t, size_t file_bytes)
{
    size_t total = strlen(t->prefix) + file_bytes + strlen(t->suffix);
    esp_err_t err = im_http_open(t->http, total);
    if (err == ESP_OK) {
        err = im_http_write(t->http, t->prefix, strlen(t->prefix));
    }
    while (err == ESP_OK && file_bytes) {
        if ((err = claw_im_gateway_check_control(&t->limit.control)) != ESP_OK) {
            break;
        }
        size_t bytes = file_bytes > TG_IO_BYTES ? TG_IO_BYTES : file_bytes;
        if (fread(t->io, 1, bytes, t->file) != bytes) {
            err = ESP_FAIL;
            break;
        }
        err = im_http_write(t->http, t->io, bytes);
        file_bytes -= bytes;
    }
    if (err == ESP_OK && (fgetc(t->file) != EOF || ferror(t->file))) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        err = im_http_write(t->http, t->suffix, strlen(t->suffix));
    }
    cJSON *result = NULL;
    if (err == ESP_OK) {
        err = im_http_read_json(t->http, &result);
    }
    if (err == ESP_OK) {
        err = check_result(&result);
    }
    cJSON_Delete(result);
    return err;
}

static esp_err_t send_media(const claw_im_gateway_media_t *media, claw_im_tg_handle_t h, bool image)
{
    const char *caption = media->caption ? media->caption : "";
    if (strlen(caption) > TG_CAPTION_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    for (const unsigned char *p = (const unsigned char *)media->chat_id; *p; ++p) {
        if (!isalnum(*p) && *p != '@' && *p != '-' && *p != '_') {
            return ESP_ERR_INVALID_ARG;
        }
    }
    const char *name = strrchr(media->path, '/');
    name = name ? name + 1 : media->path;
    if (!*name || strpbrk(name, "\r\n\"\\")) {
        return ESP_ERR_INVALID_ARG;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (*p < 32 || *p == 127) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    upload_t *t = calloc(1, sizeof(*t));
    if (!t) {
        return ESP_ERR_NO_MEM;
    }
    tg_control_init(&t->limit, h, media->control, TG_REQUEST_MS);
    t->file = fopen(media->path, "rb");
    if (!t->file) {
        esp_err_t err = errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        destroy(t);
        return err;
    }
    struct stat *st = malloc(sizeof(*st));
    if (!st) {
        destroy(t);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = fstat(fileno(t->file), st) ? ESP_FAIL : ESP_OK;
    if (err == ESP_OK && (!S_ISREG(st->st_mode) || st->st_size <= 0 || st->st_size > CLAW_IM_ATTACHMENT_MAX_BYTES)) {
        err = ESP_ERR_INVALID_SIZE;
    }
    size_t size = err == ESP_OK ? (size_t)st->st_size : 0;
    free(st);
    char boundary[48], content_type[96];
    snprintf(boundary, sizeof(boundary), "----claw-tg-%08lx%08lx", (unsigned long)esp_random(),
             (unsigned long)esp_random());
    if (strstr(caption, boundary)) {
        err = ESP_ERR_INVALID_ARG;
    }
    if (err == ESP_OK) {
        t->prefix = claw_utils_string_dup_printf(
                        "--%s\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n%s\r\n"
                        "--%s\r\nContent-Disposition: form-data; name=\"caption\"\r\n\r\n%s\r\n"
                        "--%s\r\nContent-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\nContent-Type: %s\r\n\r\n",
                        boundary, media->chat_id, boundary, caption, boundary, image ? "photo" : "document", name,
                        mime(media->path, image));
        t->suffix = claw_utils_string_dup_printf("\r\n--%s--\r\n", boundary);
        t->io = malloc(TG_IO_BYTES);
        if (!t->prefix || !t->suffix || !t->io) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        err = create_request(h, image ? "sendPhoto" : "sendDocument", &t->limit.control, &t->http);
    }
    snprintf(content_type, sizeof(content_type), "multipart/form-data; boundary=%s", boundary);
    if (err == ESP_OK) {
        err = im_http_set_header(t->http, "Content-Type", content_type);
    }
    if (err == ESP_OK) {
        err = upload(t, size);
    }
    destroy(t);
    return err;
}

esp_err_t tg_send_image(const claw_im_gateway_media_t *media, void *ctx)
{
    return send_media(media, ctx, true);
}

esp_err_t tg_send_file(const claw_im_gateway_media_t *media, void *ctx)
{
    return send_media(media, ctx, false);
}
