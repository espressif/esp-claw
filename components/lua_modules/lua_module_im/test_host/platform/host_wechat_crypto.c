/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Hardware/ROM API doubles only. Production buffering and protocol code is compiled unchanged.
#include "aes/esp_aes.h"
#include "esp_rom_md5.h"
#include <openssl/evp.h>
#include <assert.h>
#include <string.h>
int host_aes_failure;
void esp_aes_init(esp_aes_context *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
}

void esp_aes_free(esp_aes_context *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
}

int esp_aes_setkey(esp_aes_context *ctx, const unsigned char *key, unsigned bits)
{
    assert(bits == 128);
    if (host_aes_failure == 1) {
        return -1;
    }
    memcpy(ctx->key, key, 16);
    return 0;
}

int esp_aes_crypt_ecb(esp_aes_context *ctx, int mode, const unsigned char input[16], unsigned char output[16])
{
    if (host_aes_failure == 2) {
        return -1;
    }
    EVP_CIPHER_CTX *cipher = EVP_CIPHER_CTX_new();
    assert(cipher);
    assert(EVP_CipherInit_ex(cipher, EVP_aes_128_ecb(), NULL, ctx->key, NULL, mode) == 1);
    assert(EVP_CIPHER_CTX_set_padding(cipher, 0) == 1);
    int size;
    assert(EVP_CipherUpdate(cipher, output, &size, input, 16) == 1 && size == 16);
    EVP_CIPHER_CTX_free(cipher);
    return 0;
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
