/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native attachment paths, atomic file transfer and complete metadata, independent of Lua/capabilities.
#include "claw_im_attachment.h"
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cJSON.h"
#include "claw_http_policy.h"
#include "claw_paths.h"
#include "claw_utils_file.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_random.h"
#include "esp_timer.h"

#define ATTACHMENT_DEFAULT_BYTES (2 * 1024 * 1024)
#define ATTACHMENT_TIMEOUT_MS 30000
#define ATTACHMENT_SOCKET_MS 2000
#define ATTACHMENT_HEADER_BYTES 8192
#define ATTACHMENT_URL_BYTES 2048
#define ATTACHMENT_WRITE_BYTES 4096
#define ATTACHMENT_TEMP_ATTEMPTS 4
#define ATTACHMENT_COMPONENT_BYTES 32
#define ATTACHMENT_PAYLOAD_BYTES (64 * 1024)

static bool component(const char *text)
{
    if (!text || !*text || strlen(text) >= ATTACHMENT_COMPONENT_BYTES) {
        return false;
    }
    for (; *text; ++text) {
        if (!isalnum((unsigned char) * text) && *text != '_' && *text != '-') {
            return false;
        }
    }
    return true;
}

static bool data_path(const char *path, bool root_allowed)
{
    const char *root = claw_paths_get(CLAW_PATH_DATA);
    if (!root || !path || strlen(path) >= CLAW_IM_PATH_BYTES) {
        return false;
    }
    size_t root_size = strlen(root);
    if (strncmp(path, root, root_size) || (path[root_size] != '/' && !(root_allowed && !path[root_size]))) {
        return false;
    }
    for (const char *start = path + 1; *start;) {
        const char *end = strchr(start, '/');
        if (!end) {
            end = start + strlen(start);
        }
        size_t size = end - start;
        if (!size || (size == 1 && *start == '.') || (size == 2 && !memcmp(start, "..", 2)) || end[-1] == '.' ||
                end[-1] == ' ') {
            return false;
        }
        for (const char *p = start; p < end; ++p) {
            if ((unsigned char) * p < 32 || strchr("\\:*?\"<>|~", *p)) {
                return false;
            }
        }
        if (!*end) {
            break;
        }
        start = end + 1;
        if (!*start) {
            return false;
        }
    }
    return true;
}

static uint64_t hash_id(const char *text)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (; *text; ++text) {
        hash ^= (unsigned char) * text;
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static const char *mime_extension(const char *mime)
{
    static const struct {
        const char *mime, *extension;
    } known[] = {{"image/jpeg", ".jpg"}, {"image/png", ".png"},       {"image/gif", ".gif"}, {"image/webp", ".webp"},
        {"audio/mpeg", ".mp3"}, {"audio/mp3", ".mp3"},       {"audio/wav", ".wav"}, {"audio/x-wav", ".wav"},
        {"audio/ogg", ".ogg"},  {"audio/aac", ".aac"},       {"audio/amr", ".amr"}, {"audio/silk", ".silk"},
        {"audio/mp4", ".m4a"},  {"application/pdf", ".pdf"}, {"text/plain", ".txt"}
    };
    for (size_t i = 0; mime && i < sizeof(known) / sizeof(known[0]); ++i) {
        if (!strcmp(mime, known[i].mime)) {
            return known[i].extension;
        }
    }
    return ".bin";
}

static bool extension_valid(const char *text, size_t size)
{
    if (size < 2 || size >= CLAW_IM_ATTACHMENT_EXT_BYTES || text[0] != '.') {
        return false;
    }
    for (size_t i = 1; i < size; ++i) {
        if (!isalnum((unsigned char)text[i])) {
            return false;
        }
    }
    return true;
}

void claw_im_attachment_guess_extension(const char *url, const char *filename, const char *mime,
                                        char out[CLAW_IM_ATTACHMENT_EXT_BYTES])
{
    const char *candidates[] = {filename, url};
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        const char *start = candidates[i];
        if (!start) {
            continue;
        }
        const char *end = start + strcspn(start, "?#"), *dot = NULL;
        for (const char *p = start; p < end; ++p) {
            if (*p == '/' || *p == '\\') {
                dot = NULL;
            } else if (*p == '.') {
                dot = p;
            }
        }
        if (dot && extension_valid(dot, (size_t)(end - dot))) {
            size_t size = end - dot;
            memcpy(out, dot, size);
            out[size] = 0;
            return;
        }
    }
    strcpy(out, mime_extension(mime));
}

const char *claw_im_attachment_normalize_url(const char *url, char *out, size_t size)
{
    if (!url || !*url || !out || !size || strlen(url) >= ATTACHMENT_URL_BYTES) {
        return NULL;
    }
    int written = snprintf(out, size, "%s%s", !strncmp(url, "//", 2) ? "https:" : "", url);
    return written >= 0 && (size_t)written < size && claw_http_url_allowed(out, "*") ? out : NULL;
}

esp_err_t claw_im_attachment_build_saved_paths(const char *root, const char *platform, const char *chat_id,
                                               const char *message_id, const char *kind, const char *extension,
                                               char *directory, size_t directory_size, char *name, size_t name_size,
                                               char *path, size_t path_size)
{
    if (!data_path(root, true) || !component(platform) || !component(kind) || !chat_id || !*chat_id || !message_id ||
            !*message_id || !extension || !extension_valid(extension, strlen(extension)) || !directory || !name || !path ||
            !directory_size || !name_size || !path_size) {
        return ESP_ERR_INVALID_ARG;
    }
    int written = snprintf(directory, directory_size, "%s/%s/%016" PRIx64, root, platform, hash_id(chat_id));
    if (written < 0 || (size_t)written >= directory_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    written = snprintf(name, name_size, "%s_%016" PRIx64 "_%s%s", platform, hash_id(message_id), kind, extension);
    if (written < 0 || (size_t)written >= name_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    written = snprintf(path, path_size, "%s/%s", directory, name);
    if (written < 0 || (size_t)written >= path_size || !data_path(path, false)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

static esp_err_t ensure_parent(const char *path)
{
    struct directory_t {
        char path[CLAW_IM_PATH_BYTES];
        struct stat state;
    };
    struct directory_t *dir = calloc(1, sizeof(*dir));
    if (!dir) {
        return ESP_ERR_NO_MEM;
    }
    strcpy(dir->path, path);
    esp_err_t err = ESP_OK;
    const char *root = claw_paths_get(CLAW_PATH_DATA);
    if (stat(root, &dir->state) || !S_ISDIR(dir->state.st_mode)) {
        err = ESP_ERR_INVALID_STATE;
    }
    for (char *p = dir->path + strlen(root) + 1; err == ESP_OK && *p; ++p) {
        if (*p != '/') {
            continue;
        }
        *p = 0;
        if ((mkdir(dir->path, 0755) && errno != EEXIST) || stat(dir->path, &dir->state) || !S_ISDIR(dir->state.st_mode)) {
            err = ESP_FAIL;
        }
        *p = '/';
    }
    free(dir);
    return err;
}

typedef struct {
    FILE *file;
    char temporary[CLAW_IM_PATH_BYTES];
    bool owns_temporary;
    esp_http_client_config_t http;
    esp_http_client_handle_t client;
    const claw_im_gateway_control_t *parent;
    int64_t deadline;
    size_t bytes, limit, headers;
    char mime[CLAW_IM_ATTACHMENT_MIME_BYTES];
    bool has_mime;
    esp_err_t error;
} transfer_t;
static esp_err_t check(transfer_t *t)
{
    if (t->error != ESP_OK) {
        return t->error;
    }
    t->error = claw_im_gateway_check_control(t->parent);
    if (t->error == ESP_OK && esp_timer_get_time() >= t->deadline) {
        t->error = ESP_ERR_TIMEOUT;
    }
    return t->error;
}

static esp_err_t begin(transfer_t *t, const char *path, const claw_im_gateway_control_t *control)
{
    if (!data_path(path, false)) {
        return ESP_ERR_INVALID_ARG;
    }
    t->parent = control;
    t->deadline = esp_timer_get_time() + (int64_t)ATTACHMENT_TIMEOUT_MS * 1000;
    esp_err_t err = check(t);
    if (err == ESP_OK) {
        err = ensure_parent(path);
    }
    if (err != ESP_OK) {
        return err;
    }
    const char *slash = strrchr(path, '/');
    for (unsigned i = 0; i < ATTACHMENT_TEMP_ATTEMPTS; ++i) {
        int written = snprintf(t->temporary, sizeof(t->temporary), "%.*s/.im-%08" PRIx32 ".part", (int)(slash - path),
                               path, esp_random());
        if (written < 0 || (size_t)written >= sizeof(t->temporary)) {
            return ESP_ERR_INVALID_SIZE;
        }
        t->file = claw_utils_file_create_exclusive(t->temporary);
        if (t->file) {
            t->owns_temporary = true;
            return ESP_OK;
        }
        if (errno != EEXIST) {
            return ESP_FAIL;
        }
    }
    return ESP_ERR_INVALID_STATE;
}

static esp_err_t finish(transfer_t *t, const char *path, esp_err_t err)
{
    if (t->client) {
        esp_http_client_cleanup(t->client);
        t->client = NULL;
    }
    if (err == ESP_OK) {
        err = check(t);
    }
    if (t->file) {
        if ((fflush(t->file) || fsync(fileno(t->file))) && err == ESP_OK) {
            err = ESP_FAIL;
        }
        if (fclose(t->file) && err == ESP_OK) {
            err = ESP_FAIL;
        }
        t->file = NULL;
    }
    if (err == ESP_OK) {
        err = check(t);
    }
    if (err == ESP_OK) {
        if (rename(t->temporary, path)) {
            err = ESP_FAIL;
        } else {
            t->owns_temporary = false;
        }
    }
    if (t->owns_temporary) {
        remove(t->temporary);
    }
    return err;
}

static esp_err_t receive(esp_http_client_event_t *event)
{
    transfer_t *t = event->user_data;
    if (!t) {
        return ESP_ERR_INVALID_ARG;
    }
    if (event->event_id != HTTP_EVENT_ON_HEADER && event->event_id != HTTP_EVENT_ON_HEADERS_COMPLETE &&
            event->event_id != HTTP_EVENT_ON_DATA) {
        return ESP_OK;
    }
    if (check(t) != ESP_OK) {
        esp_http_client_close(event->client);
        return t->error;
    }
    if (event->event_id == HTTP_EVENT_ON_HEADER) {
        size_t size = (event->header_key ? strnlen(event->header_key, ATTACHMENT_HEADER_BYTES + 1) : 0) +
                      (event->header_value ? strnlen(event->header_value, ATTACHMENT_HEADER_BYTES + 1) : 0) + 4;
        if (size > ATTACHMENT_HEADER_BYTES - t->headers) {
            t->error = ESP_ERR_INVALID_SIZE;
        } else {
            t->headers += size;
        }
        if (t->error == ESP_OK && event->header_key && event->header_value &&
                !strcasecmp(event->header_key, "Content-Type")) {
            const char *value = event->header_value;
            while (*value == ' ' || *value == '\t') {
                ++value;
            }
            size_t length = strcspn(value, ";");
            while (length && (value[length - 1] == ' ' || value[length - 1] == '\t')) {
                --length;
            }
            if (!length || length >= sizeof(t->mime) || t->has_mime) {
                t->error = ESP_ERR_INVALID_RESPONSE;
            } else {
                for (size_t i = 0; i < length; i++) {
                    if ((unsigned char)value[i] <= 32 || (unsigned char)value[i] >= 127) {
                        t->error = ESP_ERR_INVALID_RESPONSE;
                    }
                }
                if (t->error == ESP_OK) {
                    memcpy(t->mime, value, length);
                    t->mime[length] = 0;
                    t->has_mime = true;
                }
            }
        }
    } else if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
        size_t size = (size_t)event->data_len;
        if (!event->data) {
            t->error = ESP_ERR_INVALID_ARG;
        } else if (size > t->limit - t->bytes) {
            t->error = ESP_ERR_INVALID_SIZE;
        } else if (fwrite(event->data, 1, size, t->file) != size) {
            t->error = ESP_FAIL;
        } else {
            t->bytes += size;
        }
    }
    // ESP-IDF's parser ignores event-handler errors; abort the transport as well.
    if (t->error != ESP_OK) {
        esp_http_client_close(event->client);
    }
    return t->error;
}

esp_err_t claw_im_attachment_download(const claw_im_attachment_download_config_t *c,
                                      claw_im_attachment_download_result_t *out)
{
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (!c) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *url = c->url, *path = c->path;
    size_t max_bytes = c->max_bytes;
    const claw_im_gateway_control_t *control = c->control;
    if (!url || strlen(url) >= ATTACHMENT_URL_BYTES || !claw_http_url_allowed(url, "*") ||
            max_bytes > CLAW_IM_ATTACHMENT_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (c->authorization) {
        if (!c->authorization[0] || strlen(c->authorization) > 1024 || strncmp(url, "https://", 8)) {
            return ESP_ERR_INVALID_ARG;
        }
        for (const unsigned char *p = (const unsigned char *)c->authorization; *p; p++) {
            if (*p < 32 || *p >= 127) {
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    transfer_t *t = calloc(1, sizeof(*t));
    if (!t) {
        return ESP_ERR_NO_MEM;
    }
    t->limit = max_bytes ? max_bytes : ATTACHMENT_DEFAULT_BYTES;
    esp_err_t err = begin(t, path, control);
    if (err == ESP_OK) {
        t->http.url = url;
        t->http.event_handler = receive;
        t->http.user_data = t;
        t->http.timeout_ms = claw_im_gateway_remaining_ms(control, ATTACHMENT_SOCKET_MS);
        t->http.buffer_size = 2048;
        t->http.buffer_size_tx = 1024;
        t->http.crt_bundle_attach = esp_crt_bundle_attach;
        t->http.disable_auto_redirect = true;
        if (!t->http.timeout_ms) {
            err = check(t);
        }
        if (!t->http.timeout_ms && err == ESP_OK) {
            err = ESP_ERR_TIMEOUT;
        }
        if (err == ESP_OK) {
            t->client = esp_http_client_init(&t->http);
            if (!t->client) {
                err = ESP_ERR_NO_MEM;
            }
        }
    }
    if (err == ESP_OK && c->authorization) {
        err = esp_http_client_set_header(t->client, "Authorization", c->authorization);
    }
    if (err == ESP_OK) {
        err = esp_http_client_perform(t->client);
        if (t->error != ESP_OK) {
            err = t->error;    // SDKs may swallow callback failures.
        }
        int status = esp_http_client_get_status_code(t->client);
        if (out) {
            out->http_status = status;
        }
        if (err == ESP_OK &&
                (status < 200 || status >= 300 || !t->bytes || !esp_http_client_is_complete_data_received(t->client))) {
            err = ESP_FAIL;
        }
    }
    err = finish(t, path, err);
    if (err == ESP_OK && out) {
        out->size_bytes = t->bytes;
        strcpy(out->mime, t->mime);
    }
    free(t);
    return err;
}

static esp_err_t stream_write(const unsigned char *bytes, size_t size, void *ctx)
{
    transfer_t *t = ctx;
    if (check(t) != ESP_OK) {
        return t->error;
    }
    if ((!bytes && size) || size > t->limit - t->bytes) {
        return t->error = !bytes && size ? ESP_ERR_INVALID_ARG : ESP_ERR_INVALID_SIZE;
    }
    while (size) {
        if (check(t) != ESP_OK) {
            return t->error;
        }
        size_t chunk = size > ATTACHMENT_WRITE_BYTES ? ATTACHMENT_WRITE_BYTES : size;
        if (fwrite(bytes, 1, chunk, t->file) != chunk) {
            return t->error = ESP_FAIL;
        }
        t->bytes += chunk;
        bytes += chunk;
        size -= chunk;
    }
    return check(t);
}

esp_err_t claw_im_attachment_save_stream(const claw_im_attachment_stream_config_t *c, size_t *size_bytes)
{
    if (size_bytes) {
        *size_bytes = 0;
    }
    if (!c || !c->produce || c->max_bytes > CLAW_IM_ATTACHMENT_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    transfer_t *t = calloc(1, sizeof(*t));
    if (!t) {
        return ESP_ERR_NO_MEM;
    }
    t->limit = c->max_bytes ? c->max_bytes : CLAW_IM_ATTACHMENT_MAX_BYTES;
    esp_err_t err = begin(t, c->path, c->control);
    if (err == ESP_OK) {
        err = c->produce(stream_write, t, c->ctx);
    }
    err = finish(t, c->path, err);
    if (err == ESP_OK && size_bytes) {
        *size_bytes = t->bytes;
    }
    free(t);
    return err;
}

typedef struct {
    const unsigned char *bytes;
    size_t size;
} buffer_producer_t;
static esp_err_t produce_buffer(claw_im_attachment_write_fn write, void *write_ctx, void *ctx)
{
    const buffer_producer_t *buffer = ctx;
    return write(buffer->bytes, buffer->size, write_ctx);
}

esp_err_t claw_im_attachment_save_buffer_to_file(const char *path, const unsigned char *bytes, size_t size,
                                                 const claw_im_gateway_control_t *control)
{
    if (!bytes && size) {
        return ESP_ERR_INVALID_ARG;
    }
    if (size > CLAW_IM_ATTACHMENT_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    buffer_producer_t buffer = {.bytes = bytes, .size = size};
    return claw_im_attachment_save_stream(
    &(claw_im_attachment_stream_config_t) {
        .path = path, .control = control, .produce = produce_buffer, .ctx = &buffer
    },
    NULL);
}

static bool add_text(cJSON *json, const char *key, const char *text, size_t *budget, esp_err_t *error)
{
    if (!text) {
        text = "";
    }
    size_t needed = strlen(key) + 6;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        needed += *p < 32 ? (strchr("\b\f\n\r\t", *p) ? 2 : 6) : (*p == '"' || *p == '\\') ? 2 : 1;
        if (needed > *budget) {
            *error = ESP_ERR_INVALID_SIZE;
            return false;
        }
    }
    if (needed > *budget) {
        *error = ESP_ERR_INVALID_SIZE;
        return false;
    }
    if (!cJSON_AddStringToObject(json, key, text)) {
        *error = ESP_ERR_NO_MEM;
        return false;
    }
    *budget -= needed;
    return true;
}

esp_err_t claw_im_attachment_build_payload_json(const claw_im_attachment_payload_config_t *c, char **output)
{
    if (!output) {
        return ESP_ERR_INVALID_ARG;
    }
    *output = NULL;
    if (!c || !component(c->platform) || !component(c->attachment_kind) || !c->saved_path || !c->saved_dir ||
            !c->saved_name || c->size_bytes > CLAW_IM_ATTACHMENT_MAX_BYTES || c->saved_at_ms < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *json = cJSON_CreateObject();
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    size_t budget = ATTACHMENT_PAYLOAD_BYTES - 32;
    esp_err_t error = ESP_OK;
    char timestamp[24];
    snprintf(timestamp, sizeof(timestamp), "%" PRId64, c->saved_at_ms);
    bool ok = add_text(json, "platform", c->platform, &budget, &error) &&
              add_text(json, "attachment_kind", c->attachment_kind, &budget, &error) &&
              add_text(json, "saved_path", c->saved_path, &budget, &error) &&
              add_text(json, "saved_dir", c->saved_dir, &budget, &error) &&
              add_text(json, "saved_name", c->saved_name, &budget, &error) &&
              add_text(json, "original_filename", c->original_filename, &budget, &error) &&
              add_text(json, "mime", c->mime, &budget, &error) &&
              add_text(json, "caption", c->caption, &budget, &error) &&
              add_text(json, "saved_at_ms", timestamp, &budget, &error) &&
              cJSON_AddNumberToObject(json, "size_bytes", (double)c->size_bytes);
    if (!ok && error == ESP_OK) {
        error = ESP_ERR_NO_MEM;
    }
    if (ok && c->source_key && *c->source_key) {
        if (!component(c->source_key) || cJSON_GetObjectItemCaseSensitive(json, c->source_key)) {
            error = ESP_ERR_INVALID_ARG;
        } else {
            (void)add_text(json, c->source_key, c->source_value, &budget, &error);
        }
    }
    if (error == ESP_OK) {
        *output = cJSON_PrintUnformatted(json);
        if (!*output) {
            error = ESP_ERR_NO_MEM;
        }
    }
    cJSON_Delete(json);
    return error;
}
