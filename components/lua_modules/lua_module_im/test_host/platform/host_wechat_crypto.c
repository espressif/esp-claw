/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// PSA AES and ROM MD5 doubles only. Production buffering and protocol code is compiled unchanged.
#include "psa/crypto.h"
#include "esp_rom_md5.h"
#include <openssl/evp.h>
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <string.h>
#define HOST_PSA_SLOTS 64
#define HOST_AES_BYTES 16
int host_aes_failure;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    bool used;
    unsigned char key[HOST_AES_BYTES];
} keys[HOST_PSA_SLOTS];
static struct {
    const psa_cipher_operation_t *operation;
    unsigned char key[HOST_AES_BYTES];
    int encrypt;
} operations[HOST_PSA_SLOTS];

psa_status_t psa_crypto_init(void)
{
    return PSA_SUCCESS;
}

void psa_reset_key_attributes(psa_key_attributes_t *attributes)
{
    memset(attributes, 0, sizeof(*attributes));
}

psa_status_t psa_import_key(const psa_key_attributes_t *attributes, const uint8_t *data, size_t length, mbedtls_svc_key_id_t *key)
{
    (void)attributes;
    assert(length == HOST_AES_BYTES);
    if (host_aes_failure == 1) {
        return PSA_ERROR_HARDWARE_FAILURE;
    }
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < HOST_PSA_SLOTS; ++i) {
        if (!keys[i].used) {
            keys[i].used = true;
            memcpy(keys[i].key, data, length);
            *key = i + 1;
            pthread_mutex_unlock(&lock);
            return PSA_SUCCESS;
        }
    }
    pthread_mutex_unlock(&lock);
    return PSA_ERROR_INSUFFICIENT_MEMORY;
}

psa_status_t psa_destroy_key(mbedtls_svc_key_id_t key)
{
    if (key == PSA_KEY_ID_NULL) {
        return PSA_SUCCESS;
    }
    assert(key <= HOST_PSA_SLOTS);
    pthread_mutex_lock(&lock);
    assert(keys[key - 1].used);
    memset(&keys[key - 1], 0, sizeof(keys[key - 1]));
    pthread_mutex_unlock(&lock);
    return PSA_SUCCESS;
}

static psa_status_t setup(psa_cipher_operation_t *operation, mbedtls_svc_key_id_t key, psa_algorithm_t alg, int encrypt)
{
    assert(alg == PSA_ALG_ECB_NO_PADDING && key && key <= HOST_PSA_SLOTS);
    pthread_mutex_lock(&lock);
    assert(keys[key - 1].used);
    for (unsigned i = 0; i < HOST_PSA_SLOTS; ++i) {
        if (!operations[i].operation) {
            operations[i].operation = operation;
            memcpy(operations[i].key, keys[key - 1].key, HOST_AES_BYTES);
            operations[i].encrypt = encrypt;
            pthread_mutex_unlock(&lock);
            return PSA_SUCCESS;
        }
    }
    pthread_mutex_unlock(&lock);
    return PSA_ERROR_INSUFFICIENT_MEMORY;
}

psa_status_t psa_cipher_encrypt_setup(psa_cipher_operation_t *operation, mbedtls_svc_key_id_t key, psa_algorithm_t alg)
{
    return setup(operation, key, alg, 1);
}

psa_status_t psa_cipher_decrypt_setup(psa_cipher_operation_t *operation, mbedtls_svc_key_id_t key, psa_algorithm_t alg)
{
    return setup(operation, key, alg, 0);
}

psa_status_t psa_cipher_abort(psa_cipher_operation_t *operation)
{
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < HOST_PSA_SLOTS; ++i) {
        if (operations[i].operation == operation) {
            memset(&operations[i], 0, sizeof(operations[i]));
        }
    }
    pthread_mutex_unlock(&lock);
    return PSA_SUCCESS;
}

psa_status_t psa_cipher_update(psa_cipher_operation_t *operation, const uint8_t *input, size_t input_length, uint8_t *output,
                               size_t output_size, size_t *output_length)
{
    if (host_aes_failure == 2) {
        return PSA_ERROR_HARDWARE_FAILURE;
    }
    assert(input_length == HOST_AES_BYTES && output_size >= HOST_AES_BYTES);
    unsigned char key[HOST_AES_BYTES];
    int encrypt = -1;
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < HOST_PSA_SLOTS; ++i) {
        if (operations[i].operation == operation) {
            memcpy(key, operations[i].key, HOST_AES_BYTES);
            encrypt = operations[i].encrypt;
        }
    }
    pthread_mutex_unlock(&lock);
    assert(encrypt >= 0);
    EVP_CIPHER_CTX *cipher = EVP_CIPHER_CTX_new();
    assert(cipher);
    assert(EVP_CipherInit_ex(cipher, EVP_aes_128_ecb(), NULL, key, NULL, encrypt) == 1);
    assert(EVP_CIPHER_CTX_set_padding(cipher, 0) == 1);
    int size;
    assert(EVP_CipherUpdate(cipher, output, &size, input, HOST_AES_BYTES) == 1 && size == HOST_AES_BYTES);
    EVP_CIPHER_CTX_free(cipher);
    *output_length = HOST_AES_BYTES;
    return PSA_SUCCESS;
}
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
void esp_rom_md5_init(md5_context_t *ctx)
{
    assert(MD5_Init(ctx) == 1);
}

void esp_rom_md5_update(md5_context_t *ctx, const void *bytes, uint32_t size)
{
    assert(MD5_Update(ctx, bytes, size) == 1);
}

void esp_rom_md5_final(uint8_t *digest, md5_context_t *ctx)
{
    assert(MD5_Final(digest, ctx) == 1);
    memset(ctx, 0, sizeof(*ctx));
}
#pragma GCC diagnostic pop
