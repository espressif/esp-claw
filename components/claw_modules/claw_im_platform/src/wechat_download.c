#include "claw_im_wechat_download.h"
#include "claw_im_wechat_cipher.h"
#include "claw_im_wechat_http.h"
#include "claw_im_attachment.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <string.h>
#define WECHAT_DOWNLOAD_DEFAULT_BYTES (2 * 1024 * 1024)
#define WECHAT_DOWNLOAD_TIMEOUT_MS 30000
struct download_t {
    const char *url;
    size_t maximum;
    claw_im_gateway_control_t control;
    claw_im_attachment_write_fn write;
    void *write_ctx;
    claw_im_wechat_cipher_handle_t cipher;
    unsigned char key[CLAW_IM_WECHAT_AES_BYTES];
    bool encrypted, retryable;
    esp_err_t file_error, receive_error;
};
static esp_err_t write_plaintext(const unsigned char *bytes, size_t size, void *ctx)
{
    struct download_t *d = ctx;
    if (d->file_error == ESP_OK)
        d->file_error = d->write(bytes, size, d->write_ctx);
    return d->file_error;
}
static esp_err_t write_wire(const unsigned char *bytes, size_t size, void *ctx)
{
    struct download_t *d = ctx;
    d->receive_error =
        d->encrypted ? claw_im_wechat_cipher_update(d->cipher, bytes, size) : write_plaintext(bytes, size, d);
    return d->receive_error;
}
static esp_err_t produce(claw_im_attachment_write_fn write, void *write_ctx, void *ctx)
{
    struct download_t *d = ctx;
    d->write = write;
    d->write_ctx = write_ctx;
    d->file_error = d->receive_error = ESP_OK;
    d->retryable = false;
    esp_err_t err = ESP_OK;
    if (d->encrypted)
        err = claw_im_wechat_cipher_create(&(claw_im_wechat_cipher_config_t){.key = d->key,
                                                                             .max_plaintext_bytes = d->maximum,
                                                                             .control = &d->control,
                                                                             .write = write_plaintext,
                                                                             .write_ctx = d},
                                           &d->cipher);
    claw_im_wechat_http_handle_t http = NULL;
    if (err == ESP_OK)
        err = claw_im_wechat_http_create(
            &(claw_im_wechat_http_config_t){
                .url = d->url,
                .method = HTTP_METHOD_GET,
                .control = &d->control,
                .max_response_bytes =
                    d->encrypted ? (d->maximum / CLAW_IM_WECHAT_AES_BYTES + 1) * CLAW_IM_WECHAT_AES_BYTES : d->maximum,
                .write = write_wire,
                .write_ctx = d},
            &http);
    claw_im_wechat_http_result_t response = {0};
    if (err == ESP_OK) {
        err = claw_im_wechat_http_request(http, NULL, 0, &response);
        if (err == ESP_OK && !response.body_bytes)
            err = ESP_ERR_INVALID_RESPONSE;
        d->retryable = err != ESP_OK && d->file_error == ESP_OK && d->receive_error == ESP_OK &&
                       err != CLAW_IM_ERR_CANCELLED && err != ESP_ERR_NO_MEM && err != ESP_ERR_INVALID_SIZE &&
                       err != ESP_ERR_INVALID_ARG && claw_im_gateway_check_control(&d->control) == ESP_OK &&
                       err != ESP_ERR_TIMEOUT;
    }
    if (err == ESP_OK && d->encrypted)
        err = claw_im_wechat_cipher_finish(d->cipher);
    free(response.body);
    free(response.encrypted_param);
    claw_im_wechat_http_delete(http);
    claw_im_wechat_cipher_delete(d->cipher);
    d->cipher = NULL;
    d->write = NULL;
    d->write_ctx = NULL;
    return err;
}
esp_err_t claw_im_wechat_download_file(const claw_im_wechat_download_config_t *c, size_t *size_bytes)
{
    if (!size_bytes)
        return ESP_ERR_INVALID_ARG;
    *size_bytes = 0;
    if (!c || !c->url || !c->path || c->max_plaintext_bytes > CLAW_IM_ATTACHMENT_MAX_BYTES)
        return ESP_ERR_INVALID_ARG;
    struct download_t *d = calloc(1, sizeof(*d));
    if (!d)
        return ESP_ERR_NO_MEM;
    d->maximum = c->max_plaintext_bytes ? c->max_plaintext_bytes : WECHAT_DOWNLOAD_DEFAULT_BYTES;
    d->url = c->url;
    d->encrypted = c->aes_key_base64 && *c->aes_key_base64;
    if (c->control)
        d->control = *c->control;
    int64_t deadline = esp_timer_get_time() + (int64_t)WECHAT_DOWNLOAD_TIMEOUT_MS * 1000;
    if (!d->control.deadline_us || d->control.deadline_us > deadline)
        d->control.deadline_us = deadline;
    esp_err_t err = claw_im_gateway_check_control(&d->control);
    if (err == ESP_OK && d->encrypted)
        err = claw_im_wechat_key_decode(c->aes_key_base64, d->key);
    const claw_im_attachment_stream_config_t stream = {
        .path = c->path, .max_bytes = d->maximum, .control = &d->control, .produce = produce, .ctx = d};
    if (err == ESP_OK) {
        err = claw_im_attachment_save_stream(&stream, size_bytes);
        if (err != ESP_OK && d->retryable && c->fallback_url && *c->fallback_url && strcmp(c->fallback_url, c->url)) {
            d->url = c->fallback_url;
            err = claw_im_attachment_save_stream(&stream, size_bytes);
        }
    }
    volatile unsigned char *p = (volatile unsigned char *)d;
    for (size_t i = 0; i < sizeof(*d); i++)
        p[i] = 0;
    free(d);
    return err;
}
