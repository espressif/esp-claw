/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_cipher.h"
#include "mbedtls/base64.h"
#include "psa/crypto.h"
#include <stdlib.h>
#include <string.h>
#define CIPHER_WRITE_BYTES 1024
#define CIPHER_ALGORITHM   PSA_ALG_ECB_NO_PADDING
struct claw_im_wechat_cipher_t {
    psa_key_id_t key;
    psa_cipher_operation_t operation;
    bool encrypt, has_pending, finished;
    esp_err_t error;
    const claw_im_gateway_control_t *control;
    claw_im_wechat_cipher_write_fn write;
    void *write_ctx;
    size_t limit, input_bytes, output_bytes, used, buffered;
    unsigned char block[CLAW_IM_WECHAT_AES_BYTES], pending[CLAW_IM_WECHAT_AES_BYTES],
             transformed[CLAW_IM_WECHAT_AES_BYTES];
    unsigned char output[CIPHER_WRITE_BYTES];
};
static void wipe(void *bytes, size_t length)
{
    volatile unsigned char *p = bytes;
    while (length--) {
        *p++ = 0;
    }
}

static esp_err_t check(claw_im_wechat_cipher_handle_t h)
{
    if (h->error == ESP_OK) {
        h->error = claw_im_gateway_check_control(h->control);
    }
    return h->error;
}

static esp_err_t flush(claw_im_wechat_cipher_handle_t h)
{
    if (check(h) != ESP_OK) {
        return h->error;
    }
    if (h->buffered) {
        h->error = h->write(h->output, h->buffered, h->write_ctx);
        if (h->error == ESP_OK) {
            h->output_bytes += h->buffered;
            h->buffered = 0;
        }
    }
    return check(h);
}

static esp_err_t append(claw_im_wechat_cipher_handle_t h, const unsigned char *bytes, size_t length)
{
    if (!h->encrypt && length > h->limit - h->output_bytes - h->buffered) {
        return h->error = ESP_ERR_INVALID_SIZE;
    }
    if (length > sizeof(h->output) - h->buffered && flush(h) != ESP_OK) {
        return h->error;
    }
    memcpy(h->output + h->buffered, bytes, length);
    h->buffered += length;
    if (h->buffered == sizeof(h->output)) {
        return flush(h);
    }
    return ESP_OK;
}

static esp_err_t block(claw_im_wechat_cipher_handle_t h)
{
    if (check(h) != ESP_OK) {
        return h->error;
    }
    size_t produced = 0;
    if (psa_cipher_update(&h->operation, h->block, sizeof(h->block), h->transformed, sizeof(h->transformed), &produced) != PSA_SUCCESS
            || produced != sizeof(h->transformed)) {
        return h->error = ESP_FAIL;
    }
    h->used = 0;
    if (h->encrypt) {
        return append(h, h->transformed, sizeof(h->transformed));
    }
    if (h->has_pending && append(h, h->pending, sizeof(h->pending)) != ESP_OK) {
        return h->error;
    }
    memcpy(h->pending, h->transformed, sizeof(h->pending));
    h->has_pending = true;
    return ESP_OK;
}

// One volatile key per object; the ECB operation streams whole blocks until delete.
static psa_status_t setup(claw_im_wechat_cipher_handle_t h, const unsigned char *key)
{
    psa_status_t status = psa_crypto_init();
    if (status != PSA_SUCCESS) {
        return status;
    }
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attributes, h->encrypt ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attributes, CIPHER_ALGORITHM);
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attributes, PSA_BYTES_TO_BITS(CLAW_IM_WECHAT_AES_BYTES));
    status = psa_import_key(&attributes, key, CLAW_IM_WECHAT_AES_BYTES, &h->key);
    psa_reset_key_attributes(&attributes);
    if (status != PSA_SUCCESS) {
        return status;
    }
    return h->encrypt ? psa_cipher_encrypt_setup(&h->operation, h->key, CIPHER_ALGORITHM)
           : psa_cipher_decrypt_setup(&h->operation, h->key, CIPHER_ALGORITHM);
}

esp_err_t claw_im_wechat_cipher_create(const claw_im_wechat_cipher_config_t *c, claw_im_wechat_cipher_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!c || !c->key || !c->write || c->max_plaintext_bytes > CLAW_IM_WECHAT_CRYPTO_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    claw_im_wechat_cipher_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->encrypt = c->encrypt;
    h->control = c->control;
    h->write = c->write;
    h->write_ctx = c->write_ctx;
    h->limit = c->max_plaintext_bytes ? c->max_plaintext_bytes : CLAW_IM_WECHAT_CRYPTO_MAX_BYTES;
    h->key = PSA_KEY_ID_NULL;
    h->operation = psa_cipher_operation_init();
    esp_err_t err = check(h);
    if (err == ESP_OK && setup(h, c->key) != PSA_SUCCESS) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        claw_im_wechat_cipher_delete(h);
        return err;
    }
    *out = h;
    return ESP_OK;
}

esp_err_t claw_im_wechat_cipher_update(claw_im_wechat_cipher_handle_t h, const unsigned char *bytes, size_t length)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (h->finished) {
        return ESP_ERR_INVALID_STATE;
    }
    if (check(h) != ESP_OK) {
        return h->error;
    }
    if (!bytes && length) {
        return h->error = ESP_ERR_INVALID_ARG;
    }
    size_t maximum = h->encrypt ? h->limit : (h->limit / CLAW_IM_WECHAT_AES_BYTES + 1) * CLAW_IM_WECHAT_AES_BYTES;
    if (length > maximum - h->input_bytes) {
        return h->error = ESP_ERR_INVALID_SIZE;
    }
    h->input_bytes += length;
    while (length) {
        size_t n = sizeof(h->block) - h->used;
        if (n > length) {
            n = length;
        }
        memcpy(h->block + h->used, bytes, n);
        h->used += n;
        bytes += n;
        length -= n;
        if (h->used == sizeof(h->block) && block(h) != ESP_OK) {
            return h->error;
        }
    }
    return ESP_OK;
}

esp_err_t claw_im_wechat_cipher_finish(claw_im_wechat_cipher_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (h->finished) {
        return ESP_ERR_INVALID_STATE;
    }
    if (check(h) != ESP_OK) {
        return h->error;
    }
    h->finished = true;
    if (h->encrypt) {
        unsigned char padding = sizeof(h->block) - h->used;
        memset(h->block + h->used, padding, padding);
        if (block(h) != ESP_OK) {
            return h->error;
        }
    } else {
        if (h->used || !h->has_pending) {
            return h->error = ESP_ERR_INVALID_SIZE;
        }
        unsigned padding = h->pending[CLAW_IM_WECHAT_AES_BYTES - 1];
        if (!padding || padding > CLAW_IM_WECHAT_AES_BYTES) {
            return h->error = ESP_ERR_INVALID_RESPONSE;
        }
        unsigned invalid = 0;
        for (unsigned i = 0; i < CLAW_IM_WECHAT_AES_BYTES; i++) {
            if (i < padding) {
                invalid |= h->pending[CLAW_IM_WECHAT_AES_BYTES - 1 - i] ^ padding;
            }
        }
        if (invalid) {
            return h->error = ESP_ERR_INVALID_RESPONSE;
        }
        if (append(h, h->pending, CLAW_IM_WECHAT_AES_BYTES - padding) != ESP_OK) {
            return h->error;
        }
    }
    return flush(h);
}

esp_err_t claw_im_wechat_cipher_delete(claw_im_wechat_cipher_handle_t h)
{
    if (h) {
        psa_cipher_abort(&h->operation);
        psa_destroy_key(h->key);
        wipe(h, sizeof(*h));
        free(h);
    }
    return ESP_OK;
}

static int nibble(unsigned char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

esp_err_t claw_im_wechat_key_decode_hex(const char *hex, size_t length, unsigned char out[CLAW_IM_WECHAT_AES_BYTES])
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    wipe(out, CLAW_IM_WECHAT_AES_BYTES);
    if (!hex || length != CLAW_IM_WECHAT_AES_BYTES * 2) {
        return ESP_ERR_INVALID_SIZE;
    }
    for (size_t i = 0; i < CLAW_IM_WECHAT_AES_BYTES; i++) {
        int a = nibble(hex[i * 2]), b = nibble(hex[i * 2 + 1]);
        if (a < 0 || b < 0) {
            wipe(out, CLAW_IM_WECHAT_AES_BYTES);
            return ESP_ERR_INVALID_ARG;
        }
        out[i] = (unsigned char)((a << 4) | b);
    }
    return ESP_OK;
}

esp_err_t claw_im_wechat_key_decode(const char *encoded, unsigned char out[CLAW_IM_WECHAT_AES_BYTES])
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    wipe(out, CLAW_IM_WECHAT_AES_BYTES);
    if (!encoded) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t length = strnlen(encoded, 45);
    if (length != 24 && length != 44) {
        return ESP_ERR_INVALID_SIZE;
    }
    for (size_t i = 0; i < length; i++) {
        unsigned char c = encoded[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/' ||
                c == '=')) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    unsigned char decoded[32], canonical[45];
    size_t used = 0;
    esp_err_t err = ESP_ERR_INVALID_RESPONSE;
    if (!mbedtls_base64_decode(decoded, sizeof(decoded), &used, (const unsigned char *)encoded, length)) {
        size_t canonical_length = 0;
        if (!mbedtls_base64_encode(canonical, sizeof(canonical), &canonical_length, decoded, used) &&
                canonical_length == length && !memcmp(canonical, encoded, length)) {
            if (used == CLAW_IM_WECHAT_AES_BYTES) {
                memcpy(out, decoded, used);
                err = ESP_OK;
            } else if (used == 32) {
                err = claw_im_wechat_key_decode_hex((const char *)decoded, used, out);
            }
        }
    }
    wipe(decoded, sizeof(decoded));
    wipe(canonical, sizeof(canonical));
    return err;
}
