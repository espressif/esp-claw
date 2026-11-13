// Bounded Telegram JSON and streaming multipart transport with shared cancellation/deadlines.
#include "tg_internal.h"
#include "claw_json.h"
#include "claw_utils_string.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_random.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define TG_HEADER_BYTES 8192
#define TG_IO_BYTES 2048
#define TG_CAPTION_BYTES 1024

typedef struct {
    tg_control_t limit;
    esp_http_client_config_t config;
    esp_http_client_handle_t client;
    char *url, *body, *request;
    size_t bytes, capacity, headers;
    esp_err_t error;
    FILE *file;
    char *prefix, *suffix, *io;
} transfer_t;

static esp_err_t active(transfer_t *t)
{
    if (t->error == ESP_OK)
        t->error = claw_im_gateway_check_control(&t->limit.control);
    return t->error;
}
static esp_err_t receive(esp_http_client_event_t *event)
{
    transfer_t *t = event->user_data;
    if (event->event_id != HTTP_EVENT_ON_HEADER && event->event_id != HTTP_EVENT_ON_HEADERS_COMPLETE &&
        event->event_id != HTTP_EVENT_ON_DATA)
        return ESP_OK;
    if (active(t) == ESP_OK && event->event_id == HTTP_EVENT_ON_HEADER) {
        size_t size = (event->header_key ? strnlen(event->header_key, TG_HEADER_BYTES + 1) : 0) +
                      (event->header_value ? strnlen(event->header_value, TG_HEADER_BYTES + 1) : 0) + 4;
        if (size > TG_HEADER_BYTES - t->headers)
            t->error = ESP_ERR_INVALID_SIZE;
        else
            t->headers += size;
    } else if (t->error == ESP_OK && event->event_id == HTTP_EVENT_ON_DATA) {
        if (event->data_len < 0 || (event->data_len && (!event->data || memchr(event->data, 0, event->data_len))))
            t->error = ESP_ERR_INVALID_RESPONSE;
        else if ((size_t)event->data_len > TG_RESPONSE_BYTES - t->bytes)
            t->error = ESP_ERR_INVALID_SIZE;
        else if (event->data_len > 0) {
            size_t needed = t->bytes + (size_t)event->data_len + 1;
            if (needed > t->capacity) {
                size_t capacity = t->capacity ? t->capacity * 2 : TG_IO_BYTES;
                if (capacity < needed)
                    capacity = needed;
                if (capacity > TG_RESPONSE_BYTES + 1)
                    capacity = TG_RESPONSE_BYTES + 1;
                char *next = realloc(t->body, capacity);
                if (!next)
                    t->error = ESP_ERR_NO_MEM;
                else {
                    t->body = next;
                    t->capacity = capacity;
                }
            }
            if (t->error == ESP_OK) {
                memcpy(t->body + t->bytes, event->data, event->data_len);
                t->bytes += (size_t)event->data_len;
                t->body[t->bytes] = 0;
            }
        }
    }
    if (t->error != ESP_OK)
        esp_http_client_close(event->client);
    return t->error;
}
static void destroy(transfer_t *t)
{
    if (!t)
        return;
    if (t->client)
        esp_http_client_cleanup(t->client);
    if (t->file)
        fclose(t->file);
    free(t->url);
    free(t->body);
    free(t->request);
    free(t->prefix);
    free(t->suffix);
    free(t->io);
    free(t);
}
static esp_err_t connect_request(transfer_t *t, claw_im_tg_handle_t h, const char *method,
                                 const claw_im_gateway_control_t *parent)
{
    tg_control_init(&t->limit, h, parent, TG_REQUEST_MS);
    esp_err_t err = active(t);
    if (err != ESP_OK)
        return err;
    t->url = claw_utils_string_dup_printf(TG_API_BASE "/bot%s/%s", h->token, method);
    if (!t->url)
        return ESP_ERR_NO_MEM;
    t->config.url = t->url;
    t->config.method = HTTP_METHOD_POST;
    t->config.event_handler = receive;
    t->config.user_data = t;
    t->config.timeout_ms = claw_im_gateway_remaining_ms(&t->limit.control, TG_SOCKET_MS);
    if (!t->config.timeout_ms)
        return ESP_ERR_TIMEOUT;
    t->config.buffer_size = TG_IO_BYTES;
    t->config.buffer_size_tx = TG_IO_BYTES;
    t->config.crt_bundle_attach = esp_crt_bundle_attach;
    t->config.disable_auto_redirect = true;
    t->client = esp_http_client_init(&t->config);
    return t->client ? ESP_OK : ESP_ERR_NO_MEM;
}
static esp_err_t response(transfer_t *t, esp_err_t err, cJSON **out)
{
    if (active(t) != ESP_OK)
        return t->error;
    if (err != ESP_OK)
        return err;
    int status = esp_http_client_get_status_code(t->client);
    if (status < 200 || status >= 300 || !esp_http_client_is_complete_data_received(t->client))
        return ESP_ERR_INVALID_RESPONSE;
    cJSON *root = claw_json_parse_bounded(t->body, t->bytes, TG_RESPONSE_BYTES);
    if (!cJSON_IsObject(root) || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "ok")) ||
        !cJSON_GetObjectItemCaseSensitive(root, "result")) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out = root;
    return ESP_OK;
}
esp_err_t tg_request(claw_im_tg_handle_t h, const char *method, const cJSON *body,
                     const claw_im_gateway_control_t *control, cJSON **out)
{
    *out = NULL;
    transfer_t *t = calloc(1, sizeof(*t));
    if (!t)
        return ESP_ERR_NO_MEM;
    t->request = cJSON_PrintUnformatted(body);
    esp_err_t err = t->request ? connect_request(t, h, method, control) : ESP_ERR_NO_MEM;
    if (err == ESP_OK)
        err = esp_http_client_set_header(t->client, "Content-Type", "application/json");
    if (err == ESP_OK)
        err = esp_http_client_set_post_field(t->client, t->request, strlen(t->request));
    if (err == ESP_OK)
        err = response(t, esp_http_client_perform(t->client), out);
    destroy(t);
    return err;
}
esp_err_t tg_send_message(const claw_im_gateway_message_t *message, void *ctx)
{
    tg_control_t control;
    tg_control_init(&control, ctx, message->control, TG_SEND_MS);
    size_t length = strlen(message->message), offset = 0;
    while (offset < length) {
        esp_err_t err = claw_im_gateway_check_control(&control.control);
        if (err != ESP_OK)
            return err;
        size_t size = length - offset;
        if (size > TG_TEXT_CHUNK_BYTES)
            size = claw_utils_utf8_prefix_len(message->message + offset, TG_TEXT_CHUNK_BYTES);
        if (!size)
            return ESP_ERR_INVALID_ARG;
        char *chunk = strndup(message->message + offset, size);
        cJSON *body = cJSON_CreateObject(), *result = NULL;
        if (!chunk || !body || !cJSON_AddStringToObject(body, "chat_id", message->chat_id) ||
            !cJSON_AddStringToObject(body, "text", chunk))
            err = ESP_ERR_NO_MEM;
        else
            err = tg_request(ctx, "sendMessage", body, &control.control, &result);
        free(chunk);
        cJSON_Delete(body);
        cJSON_Delete(result);
        if (err != ESP_OK)
            return err; // Earlier chunks may already be delivered; never retry the whole send.
        offset += size;
    }
    return ESP_OK;
}
static const char *mime(const char *path, bool image)
{
    const char *ext = strrchr(path, '.');
    if (ext) {
        if (!strcasecmp(ext, ".png"))
            return "image/png";
        if (!strcasecmp(ext, ".gif"))
            return "image/gif";
        if (!strcasecmp(ext, ".webp"))
            return "image/webp";
        if (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg"))
            return "image/jpeg";
        if (!strcasecmp(ext, ".pdf"))
            return "application/pdf";
        if (!strcasecmp(ext, ".txt"))
            return "text/plain";
        if (!strcasecmp(ext, ".json"))
            return "application/json";
    }
    return image ? "image/jpeg" : "application/octet-stream";
}
static esp_err_t write_all(transfer_t *t, const char *data, size_t bytes)
{
    while (bytes) {
        esp_err_t err = active(t);
        if (err != ESP_OK)
            return err;
        int size = bytes > TG_IO_BYTES ? TG_IO_BYTES : (int)bytes;
        int written = esp_http_client_write(t->client, data, size);
        if (written <= 0 || written > size)
            return ESP_FAIL;
        data += written;
        bytes -= written;
    }
    return ESP_OK;
}
static esp_err_t upload(transfer_t *t, size_t file_bytes)
{
    size_t total = strlen(t->prefix) + file_bytes + strlen(t->suffix);
    esp_err_t err = esp_http_client_open(t->client, (int)total);
    if (err == ESP_OK)
        err = write_all(t, t->prefix, strlen(t->prefix));
    while (err == ESP_OK && file_bytes) {
        if ((err = active(t)) != ESP_OK)
            break;
        size_t bytes = file_bytes > TG_IO_BYTES ? TG_IO_BYTES : file_bytes;
        if (fread(t->io, 1, bytes, t->file) != bytes) {
            err = ESP_FAIL;
            break;
        }
        err = write_all(t, t->io, bytes);
        file_bytes -= bytes;
    }
    if (err == ESP_OK && (fgetc(t->file) != EOF || ferror(t->file)))
        err = ESP_FAIL;
    if (err == ESP_OK)
        err = write_all(t, t->suffix, strlen(t->suffix));
    if (err == ESP_OK && esp_http_client_fetch_headers(t->client) < 0)
        err = ESP_FAIL;
    while (err == ESP_OK && !esp_http_client_is_complete_data_received(t->client)) {
        if ((err = active(t)) != ESP_OK)
            break;
        // The SDK emits ON_DATA both while fetching headers and while reading the remaining body.
        int bytes = esp_http_client_read(t->client, t->io, TG_IO_BYTES);
        if (bytes <= 0)
            err = ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *result = NULL;
    err = response(t, err, &result);
    cJSON_Delete(result);
    return err;
}
static esp_err_t send_media(const claw_im_gateway_media_t *media, claw_im_tg_handle_t h, bool image)
{
    const char *caption = media->caption ? media->caption : "";
    if (strlen(caption) > TG_CAPTION_BYTES)
        return ESP_ERR_INVALID_SIZE;
    for (const unsigned char *p = (const unsigned char *)media->chat_id; *p; ++p)
        if (!isalnum(*p) && *p != '@' && *p != '-' && *p != '_')
            return ESP_ERR_INVALID_ARG;
    const char *name = strrchr(media->path, '/');
    name = name ? name + 1 : media->path;
    if (!*name || strpbrk(name, "\r\n\"\\"))
        return ESP_ERR_INVALID_ARG;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (*p < 32 || *p == 127)
            return ESP_ERR_INVALID_ARG;
    transfer_t *t = calloc(1, sizeof(*t));
    if (!t)
        return ESP_ERR_NO_MEM;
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
    if (err == ESP_OK && (!S_ISREG(st->st_mode) || st->st_size <= 0 || st->st_size > CLAW_IM_ATTACHMENT_MAX_BYTES))
        err = ESP_ERR_INVALID_SIZE;
    size_t size = err == ESP_OK ? (size_t)st->st_size : 0;
    free(st);
    char boundary[48], content_type[96];
    snprintf(boundary, sizeof(boundary), "----claw-tg-%08lx%08lx", (unsigned long)esp_random(),
             (unsigned long)esp_random());
    if (strstr(caption, boundary))
        err = ESP_ERR_INVALID_ARG;
    if (err == ESP_OK) {
        t->prefix = claw_utils_string_dup_printf(
            "--%s\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n%s\r\n"
            "--%s\r\nContent-Disposition: form-data; name=\"caption\"\r\n\r\n%s\r\n"
            "--%s\r\nContent-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\nContent-Type: %s\r\n\r\n",
            boundary, media->chat_id, boundary, caption, boundary, image ? "photo" : "document", name,
            mime(media->path, image));
        t->suffix = claw_utils_string_dup_printf("\r\n--%s--\r\n", boundary);
        t->io = malloc(TG_IO_BYTES);
        if (!t->prefix || !t->suffix || !t->io)
            err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK)
        err = connect_request(t, h, image ? "sendPhoto" : "sendDocument", media->control);
    snprintf(content_type, sizeof(content_type), "multipart/form-data; boundary=%s", boundary);
    if (err == ESP_OK)
        err = esp_http_client_set_header(t->client, "Content-Type", content_type);
    if (err == ESP_OK)
        err = upload(t, size);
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
