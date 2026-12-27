/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_upload.h"
#include "wechat_http.h"
#include "wechat_cipher.h"
#include "esp_rom_md5.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#define WECHAT_UPLOAD_IO_BYTES 2048
#define WECHAT_UPLOAD_TIMEOUT_MS 120000
struct claw_im_wechat_upload_t {
    int fd;
    struct stat state;
    claw_im_gateway_control_t control;
    claw_im_wechat_upload_info_t info;
    claw_im_wechat_cipher_handle_t cipher;
    claw_im_wechat_http_handle_t http;
    md5_context_t md5;
    unsigned char key[16], digest[16], io[WECHAT_UPLOAD_IO_BYTES];
    bool started;
};
static void wipe(void *bytes, size_t size)
{
    volatile unsigned char *p = bytes;
    while (size--) {
        *p++ = 0;
    }
}

static void hex(const unsigned char *bytes, size_t size, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < size; i++) {
        out[i * 2] = digits[bytes[i] >> 4];
        out[i * 2 + 1] = digits[bytes[i] & 15];
    }
    out[size * 2] = 0;
}

static esp_err_t write_ciphertext(const unsigned char *bytes, size_t size, void *ctx)
{
    claw_im_wechat_upload_handle_t h = ctx;
    return claw_im_wechat_http_write(h->http, bytes, size);
}

static esp_err_t discard_response(const unsigned char *bytes, size_t size, void *ctx)
{
    // CDN success is the complete HTTP status plus x-encrypted-param, not the optional response body.
    (void)bytes;
    (void)size;
    (void)ctx;
    return ESP_OK;
}

static esp_err_t scan(claw_im_wechat_upload_handle_t h, bool encrypt, unsigned char digest[16])
{
    esp_err_t err = claw_im_gateway_check_control(&h->control);
    if (err == ESP_OK && lseek(h->fd, 0, SEEK_SET) < 0) {
        err = ESP_FAIL;
    }
    esp_rom_md5_init(&h->md5);
    size_t remaining = h->info.plaintext_bytes;
    while (err == ESP_OK && remaining) {
        err = claw_im_gateway_check_control(&h->control);
        if (err != ESP_OK) {
            break;
        }
        size_t n = remaining > sizeof(h->io) ? sizeof(h->io) : remaining;
        ssize_t count = read(h->fd, h->io, n);
        if (count <= 0) {
            err = ESP_FAIL;
            break;
        }
        n = (size_t)count;
        esp_rom_md5_update(&h->md5, h->io, n);
        if (encrypt) {
            err = claw_im_wechat_cipher_update(h->cipher, h->io, n);
        }
        remaining -= n;
    }
    if (err == ESP_OK) {
        ssize_t extra = read(h->fd, h->io, 1);
        if (extra) {
            err = extra > 0 ? ESP_ERR_INVALID_SIZE : ESP_FAIL;
        }
    }
    esp_rom_md5_final(digest, &h->md5);
    if (err == ESP_OK) {
        err = claw_im_gateway_check_control(&h->control);
    }
    return err;
}

esp_err_t claw_im_wechat_upload_delete(claw_im_wechat_upload_handle_t h)
{
    if (h) {
        claw_im_wechat_cipher_delete(h->cipher);
        claw_im_wechat_http_delete(h->http);
        if (h->fd >= 0) {
            close(h->fd);
        }
        wipe(h, sizeof(*h));
        free(h);
    }
    return ESP_OK;
}

esp_err_t claw_im_wechat_upload_create(const claw_im_wechat_upload_config_t *c, claw_im_wechat_upload_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!c || !c->path || !*c->path || strnlen(c->path, CLAW_IM_PATH_BYTES) == CLAW_IM_PATH_BYTES ||
            c->max_file_bytes > CLAW_IM_WECHAT_CRYPTO_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    claw_im_wechat_upload_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->fd = -1;
    if (c->control) {
        h->control = *c->control;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)WECHAT_UPLOAD_TIMEOUT_MS * 1000;
    if (!h->control.deadline_us || h->control.deadline_us > deadline) {
        h->control.deadline_us = deadline;
    }
    esp_err_t err = claw_im_gateway_check_control(&h->control);
    if (err == ESP_OK && (h->fd = open(c->path, O_RDONLY | O_NONBLOCK)) < 0) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK && (fstat(h->fd, &h->state) || !S_ISREG(h->state.st_mode))) {
        err = ESP_ERR_INVALID_ARG;
    }
    size_t maximum = c->max_file_bytes ? c->max_file_bytes : CLAW_IM_WECHAT_CRYPTO_MAX_BYTES;
    if (err == ESP_OK && (h->state.st_size < 0 || (uint64_t)h->state.st_size > maximum)) {
        err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) {
        h->info.plaintext_bytes = (size_t)h->state.st_size;
        h->info.ciphertext_bytes = (h->info.plaintext_bytes / CLAW_IM_WECHAT_AES_BYTES + 1) * CLAW_IM_WECHAT_AES_BYTES;
        err = scan(h, false, h->digest);
    }
    if (err == ESP_OK) {
        hex(h->digest, sizeof(h->digest), h->info.md5_hex);
        esp_fill_random(h->key, sizeof(h->key));
        hex(h->key, sizeof(h->key), h->info.aes_key_hex);
        size_t used = 0;
        if (mbedtls_base64_encode((unsigned char *)h->info.aes_key_base64, sizeof(h->info.aes_key_base64), &used,
                                  (unsigned char *)h->info.aes_key_hex, strlen(h->info.aes_key_hex))) {
            err = ESP_FAIL;
        } else {
            h->info.aes_key_base64[used] = 0;
        }
        unsigned char filekey[16];
        esp_fill_random(filekey, sizeof(filekey));
        hex(filekey, sizeof(filekey), h->info.filekey_hex);
        wipe(filekey, sizeof(filekey));
    }
    if (err != ESP_OK) {
        claw_im_wechat_upload_delete(h);
        return err;
    }
    *out = h;
    return ESP_OK;
}

const claw_im_wechat_upload_info_t *claw_im_wechat_upload_get_info(claw_im_wechat_upload_handle_t h)
{
    return h ? &h->info : NULL;
}

esp_err_t claw_im_wechat_upload_send(claw_im_wechat_upload_handle_t h, const char *url, char **out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!h || !url) {
        return ESP_ERR_INVALID_ARG;
    }
    if (h->started) {
        return ESP_ERR_INVALID_STATE;
    }
    h->started = true;
    esp_err_t err = claw_im_wechat_http_create(
    &(claw_im_wechat_http_config_t) {
        .url = url, .method = HTTP_METHOD_POST, .control = &h->control,
        .write = discard_response
    }, &h->http);
    if (err == ESP_OK) {
        err = claw_im_wechat_http_set_header(h->http, "Content-Type", "application/octet-stream");
    }
    if (err == ESP_OK) {
        err = claw_im_wechat_cipher_create(
        &(claw_im_wechat_cipher_config_t) {
            .key = h->key, .encrypt = true, .control = &h->control, .write = write_ciphertext, .write_ctx = h
        },
        &h->cipher);
    }
    // Recheck the retained descriptor before admitting upload network effects.
    if (err == ESP_OK &&
            (fstat(h->fd, &h->state) || h->state.st_size < 0 || (uint64_t)h->state.st_size != h->info.plaintext_bytes)) {
        err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) {
        err = claw_im_wechat_http_open(h->http, h->info.ciphertext_bytes);
    }
    unsigned char digest[16];
    if (err == ESP_OK) {
        err = scan(h, true, digest);
    }
    if (err == ESP_OK && memcmp(digest, h->digest, sizeof(digest))) {
        err = ESP_ERR_INVALID_STATE;
    }
    wipe(digest, sizeof(digest));
    if (err == ESP_OK) {
        err = claw_im_wechat_cipher_finish(h->cipher);
    }
    claw_im_wechat_http_result_t result = {0};
    if (err == ESP_OK) {
        err = claw_im_wechat_http_finish(h->http, &result);
    }
    if (err == ESP_OK && !result.encrypted_param) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err == ESP_OK) {
        *out = result.encrypted_param;
        result.encrypted_param = NULL;
    }
    free(result.body);
    free(result.encrypted_param);
    claw_im_wechat_cipher_delete(h->cipher);
    h->cipher = NULL;
    claw_im_wechat_http_delete(h->http);
    h->http = NULL;
    return err;
}
