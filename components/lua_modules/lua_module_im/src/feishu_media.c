/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Feishu media stays in bounded native buffers and atomically committed files.
#include "feishu_api_internal.h"
#include "claw_utils_string.h"
#include "esp_random.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    FILE *file;
    im_http_handle_t http;
    char *prefix, *suffix;
    unsigned char io[IM_HTTP_IO_BYTES];
} upload_t;
static void destroy(upload_t *t)
{
    if (!t) {
        return;
    }
    if (t->file) {
        fclose(t->file);
    }
    im_http_delete(t->http);
    free(t->prefix);
    free(t->suffix);
    free(t);
}

static const char *mime(const char *path, bool image)
{
    const char *extension = strrchr(path, '.');
    if (extension) {
        if (!strcasecmp(extension, ".png")) {
            return "image/png";
        }
        if (!strcasecmp(extension, ".gif")) {
            return "image/gif";
        }
        if (!strcasecmp(extension, ".webp")) {
            return "image/webp";
        }
        if (!strcasecmp(extension, ".jpg") || !strcasecmp(extension, ".jpeg")) {
            return "image/jpeg";
        }
    }
    return image ? "image/jpeg" : "application/octet-stream";
}

static esp_err_t upload(claw_im_feishu_api_handle_t h, const char *path, bool image,
                        const claw_im_gateway_control_t *control, char **out_key)
{
    *out_key = NULL;
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    if (!*name || strpbrk(name, "\r\n\"\\")) {
        return ESP_ERR_INVALID_ARG;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        if (*p < 32 || *p == 127) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    upload_t *t = calloc(1, sizeof(*t));
    if (!t) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_im_gateway_check_control(control);
    if (err == ESP_OK) {
        t->file = fopen(path, "rb");
        if (!t->file) {
            err = errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        }
    }
    size_t bytes = 0;
    if (err == ESP_OK) {
        struct stat *st = malloc(sizeof(*st));
        if (!st) {
            err = ESP_ERR_NO_MEM;
        } else if (fstat(fileno(t->file), st)) {
            err = ESP_FAIL;
        } else if (!S_ISREG(st->st_mode) || st->st_size <= 0 || st->st_size > CLAW_IM_ATTACHMENT_MAX_BYTES) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            bytes = (size_t)st->st_size;
        }
        free(st);
    }
    char boundary[48], type[96];
    snprintf(boundary, sizeof(boundary), "----claw-feishu-%08lx%08lx", (unsigned long)esp_random(),
             (unsigned long)esp_random());
    if (err == ESP_OK) {
        const char *field = image ? "image" : "file";
        char *extra =
            image ? strdup("")
            : claw_utils_string_dup_printf(
                "--%s\r\nContent-Disposition: form-data; name=\"file_name\"\r\n\r\n%s\r\n", boundary, name);
        if (extra) {
            t->prefix = claw_utils_string_dup_printf(
                            "--%s\r\nContent-Disposition: form-data; name=\"%s_type\"\r\n\r\n%s\r\n%s"
                            "--%s\r\nContent-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\nContent-Type: %s\r\n\r\n",
                            boundary, field, image ? "message" : "stream", extra, boundary, field, name, mime(path, image));
        }
        free(extra);
        t->suffix = claw_utils_string_dup_printf("\r\n--%s--\r\n", boundary);
        if (!t->prefix || !t->suffix) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        err = feishu_api_authorized(h, image ? FEISHU_API_BASE "/im/v1/images" : FEISHU_API_BASE "/im/v1/files",
                                    control, &t->http);
    }
    snprintf(type, sizeof(type), "multipart/form-data; boundary=%s", boundary);
    if (err == ESP_OK) {
        err = im_http_set_header(t->http, "Content-Type", type);
    }
    if (err == ESP_OK) {
        err = im_http_open(t->http, strlen(t->prefix) + bytes + strlen(t->suffix));
    }
    if (err == ESP_OK) {
        err = im_http_write(t->http, t->prefix, strlen(t->prefix));
    }
    for (size_t offset = 0; err == ESP_OK && offset < bytes;) {
        err = claw_im_gateway_check_control(control);
        if (err != ESP_OK) {
            break;
        }
        size_t count = bytes - offset;
        if (count > sizeof(t->io)) {
            count = sizeof(t->io);
        }
        if (fread(t->io, 1, count, t->file) != count) {
            err = ESP_FAIL;
            break;
        }
        err = im_http_write(t->http, t->io, count);
        offset += count;
    }
    if (err == ESP_OK && (fgetc(t->file) != EOF || ferror(t->file))) {
        err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) {
        err = im_http_write(t->http, t->suffix, strlen(t->suffix));
    }
    cJSON *root = NULL;
    if (err == ESP_OK) {
        err = im_http_read_json(t->http, &root);
    }
    esp_err_t protocol = feishu_api_check_result(h, t->http, root);
    if (err == ESP_OK) {
        err = protocol;
    }
    if (err == ESP_OK) {
        cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
        const char *key =
            cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, image ? "image_key" : "file_key"));
        if (!key || !*key || strlen(key) >= FEISHU_RESOURCE_KEY_BYTES) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else if (!(*out_key = strdup(key))) {
            err = ESP_ERR_NO_MEM;
        }
    }
    cJSON_Delete(root);
    destroy(t);
    return err;
}

static esp_err_t send_media(claw_im_feishu_api_handle_t h, const claw_im_gateway_media_t *m, bool image)
{
    if (!h || !m || !m->chat_id || !*m->chat_id || strlen(m->chat_id) >= CLAW_IM_CHAT_BYTES || !m->path || !*m->path ||
            strlen(m->path) >= CLAW_IM_PATH_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (m->caption && strlen(m->caption) > CLAW_IM_TEXT_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    feishu_api_control_t limit;
    feishu_api_control_init(&limit, h, m->control, FEISHU_API_SEND_MS);
    char *key = NULL;
    // Allocate the content tree before upload; this operation still has unavoidable remote partial-success states.
    cJSON *content = cJSON_CreateObject();
    esp_err_t err = content ? upload(h, m->path, image, &limit.control, &key) : ESP_ERR_NO_MEM;
    if (err == ESP_OK && !cJSON_AddStringToObject(content, image ? "image_key" : "file_key", key)) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        err = feishu_api_send_content(h, m->chat_id, image ? "image" : "file", content, &limit.control);
    }
    cJSON_Delete(content);
    free(key);
    if (err == ESP_OK && m->caption && *m->caption) {
        err = claw_im_feishu_api_send_text(
        h, &(claw_im_gateway_message_t) {
            .chat_id = m->chat_id, .message = m->caption, .control = &limit.control
        });
    }
    return err;
}

esp_err_t claw_im_feishu_api_send_image(claw_im_feishu_api_handle_t h, const claw_im_gateway_media_t *media)
{
    return send_media(h, media, true);
}

esp_err_t claw_im_feishu_api_send_file(claw_im_feishu_api_handle_t h, const claw_im_gateway_media_t *media)
{
    return send_media(h, media, false);
}

static char *path_segment(const char *value, size_t maximum)
{
    if (!value || !*value || strlen(value) > maximum) {
        return NULL;
    }
    char *out = malloc(strlen(value) * 3 + 1);
    if (!out) {
        return NULL;
    }
    static const char hex[] = "0123456789ABCDEF";
    size_t i = 0;
    for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-') {
            out[i++] = *p;
        } else {
            out[i++] = '%';
            out[i++] = hex[*p >> 4];
            out[i++] = hex[*p & 15];
        }
    }
    out[i] = 0;
    return out;
}

esp_err_t claw_im_feishu_api_download(claw_im_feishu_api_handle_t h, const claw_im_feishu_resource_config_t *c,
                                      claw_im_attachment_download_result_t *out)
{
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (!h || !c || !c->message_id || !*c->message_id || strlen(c->message_id) >= CLAW_IM_CHAT_BYTES ||
            !c->resource_key || !*c->resource_key || strlen(c->resource_key) >= FEISHU_RESOURCE_KEY_BYTES || !c->kind ||
            (strcmp(c->kind, "image") && strcmp(c->kind, "file")) || !c->path ||
            c->max_bytes > CLAW_IM_ATTACHMENT_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    feishu_api_control_t limit;
    feishu_api_control_init(&limit, h, c->control, IM_HTTP_REQUEST_MS);
    claw_im_attachment_download_result_t result = {0};
    char *message = path_segment(c->message_id, CLAW_IM_CHAT_BYTES - 1),
          *key = path_segment(c->resource_key, FEISHU_RESOURCE_KEY_BYTES - 1), *auth = NULL;
    char *url = message && key ? claw_utils_string_dup_printf(FEISHU_API_BASE "/im/v1/messages/%s/resources/%s?type=%s",
                                                              message, key, c->kind)
                : NULL;
    free(message);
    free(key);
    esp_err_t err = url ? feishu_api_get_auth(h, &limit.control, &auth) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = claw_im_attachment_download(&(claw_im_attachment_download_config_t) {
            .url = url,
            .path = c->path,
            .max_bytes = c->max_bytes,
            .authorization = auth,
            .control = &limit.control
        },
        &result);
    }
    // A binary resource endpoint can report an expired token as HTTP 400/401.
    // Refresh the next call only; never replay an uncertain download automatically.
    if (result.http_status == 400 || result.http_status == 401) {
        atomic_store(&h->refresh, true);
    }
    if (out) {
        *out = result;
    }
    free(url);
    free(auth);
    return err;
}
