#include "claw_im_wechat_cipher.h"
#include "aes/esp_aes.h"
#include "mbedtls/base64.h"
#include <openssl/evp.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static bool fail_allocation, stopped;
static int aes_failure;
static int64_t now = 1000;
void *__real_calloc(size_t, size_t);
void *__wrap_calloc(size_t count, size_t size)
{
    return fail_allocation ? NULL : __real_calloc(count, size);
}
int64_t esp_timer_get_time(void)
{
    return now;
}
const char *esp_err_to_name(esp_err_t e)
{
    (void)e;
    return "host-error";
}
static bool cancelled(void *ctx)
{
    (void)ctx;
    return stopped;
}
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
    if (aes_failure == 1)
        return -1;
    memcpy(ctx->key, key, 16);
    return 0;
}
int esp_aes_crypt_ecb(esp_aes_context *ctx, int mode, const unsigned char input[16], unsigned char output[16])
{
    if (aes_failure == 2)
        return -1;
    EVP_CIPHER_CTX *cipher = EVP_CIPHER_CTX_new();
    assert(cipher);
    assert(EVP_CipherInit_ex(cipher, EVP_aes_128_ecb(), NULL, ctx->key, NULL, mode) == 1);
    assert(EVP_CIPHER_CTX_set_padding(cipher, 0) == 1);
    int size;
    assert(EVP_CipherUpdate(cipher, output, &size, input, 16) == 1 && size == 16);
    EVP_CIPHER_CTX_free(cipher);
    return 0;
}
typedef struct {
    unsigned char *bytes;
    size_t length, capacity, calls;
    int failure;
} sink_t;
static esp_err_t write_bytes(const unsigned char *bytes, size_t length, void *ctx)
{
    sink_t *sink = ctx;
    assert(length > 0 && length <= 1024 && length <= sink->capacity - sink->length);
    sink->calls++;
    if (sink->failure == 1)
        return ESP_FAIL;
    memcpy(sink->bytes + sink->length, bytes, length);
    sink->length += length;
    if (sink->failure == 2)
        stopped = true;
    if (sink->failure == 3)
        now = 3000;
    return ESP_OK;
}
static const unsigned char key[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
static const claw_im_gateway_control_t control = {.stop_requested = cancelled, .deadline_us = 2000};
static claw_im_wechat_cipher_handle_t create(bool encrypt, size_t maximum, sink_t *sink)
{
    claw_im_wechat_cipher_handle_t cipher = NULL;
    assert(claw_im_wechat_cipher_create(&(claw_im_wechat_cipher_config_t){.key = key,
                                                                          .encrypt = encrypt,
                                                                          .max_plaintext_bytes = maximum,
                                                                          .control = &control,
                                                                          .write = write_bytes,
                                                                          .write_ctx = sink},
                                        &cipher) == ESP_OK);
    return cipher;
}
static void encrypt_reference(const unsigned char *input, size_t length, unsigned char *out, size_t *out_length)
{
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    assert(c);
    assert(EVP_EncryptInit_ex(c, EVP_aes_128_ecb(), NULL, key, NULL) == 1);
    int first, second;
    assert(EVP_EncryptUpdate(c, out, &first, input, length) == 1);
    assert(EVP_EncryptFinal_ex(c, out + first, &second) == 1);
    *out_length = first + second;
    EVP_CIPHER_CTX_free(c);
}
static void roundtrip(size_t length, size_t chunk)
{
    unsigned char *plain = malloc(length + 1), *encrypted = malloc(length + 32), *decoded = malloc(length + 16),
                  *reference = malloc(length + 32);
    assert(plain && encrypted && decoded && reference);
    for (size_t i = 0; i < length; i++)
        plain[i] = i % 251;
    sink_t encryption = {.bytes = encrypted, .capacity = length + 32};
    claw_im_wechat_cipher_handle_t c = create(true, length ? length : 1, &encryption);
    for (size_t offset = 0; offset < length;) {
        size_t n = length - offset;
        if (n > chunk)
            n = chunk;
        assert(claw_im_wechat_cipher_update(c, plain + offset, n) == ESP_OK);
        offset += n;
    }
    assert(claw_im_wechat_cipher_finish(c) == ESP_OK);
    assert(claw_im_wechat_cipher_finish(c) == ESP_ERR_INVALID_STATE &&
           claw_im_wechat_cipher_update(c, NULL, 0) == ESP_ERR_INVALID_STATE);
    claw_im_wechat_cipher_delete(c);
    size_t reference_length = 0;
    encrypt_reference(plain, length, reference, &reference_length);
    assert(reference_length == encryption.length && !memcmp(reference, encrypted, reference_length));
    sink_t decryption = {.bytes = decoded, .capacity = length + 16};
    c = create(false, length ? length : 1, &decryption);
    for (size_t offset = 0; offset < encryption.length;) {
        size_t n = encryption.length - offset;
        if (n > chunk)
            n = chunk;
        assert(claw_im_wechat_cipher_update(c, encrypted + offset, n) == ESP_OK);
        offset += n;
    }
    assert(claw_im_wechat_cipher_finish(c) == ESP_OK && decryption.length == length && !memcmp(decoded, plain, length));
    claw_im_wechat_cipher_delete(c);
    free(plain);
    free(encrypted);
    free(decoded);
    free(reference);
}
static void keys(void)
{
    unsigned char result[16];
    const char *hex = "000102030405060708090a0b0c0d0e0f";
    // Deliberately not NUL-terminated: the production parser must obey the byte length.
    char *raw = malloc(32);
    memcpy(raw, hex, 32);
    assert(claw_im_wechat_key_decode_hex(raw, 32, result) == ESP_OK && !memcmp(result, key, 16));
    free(raw);
    assert(claw_im_wechat_key_decode_hex("1z0102030405060708090a0b0c0d0e0f", 32, result) != ESP_OK);
    for (size_t i = 0; i < 16; i++)
        assert(!result[i]);
    assert(claw_im_wechat_key_decode("AAECAwQFBgcICQoLDA0ODw==", result) == ESP_OK && !memcmp(result, key, 16));
    unsigned char encoded[64];
    size_t length;
    assert(!mbedtls_base64_encode(encoded, sizeof(encoded), &length, (const unsigned char *)hex, 32));
    encoded[length] = 0;
    assert(claw_im_wechat_key_decode((const char *)encoded, result) == ESP_OK && !memcmp(result, key, 16));
    const char *invalid[] = {"",
                             "AAECAwQFBgcICQoLDA0ODw= ",
                             "AAAAAAAAAAAAAAAAAAAAAA=A",
                             "AAAAAAAAAAAAAAAAAAAA====",
                             "AAECAwQFBgcICQoLDA0ODx==",
                             "not-base64-key-string!!!!"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
        assert(claw_im_wechat_key_decode(invalid[i], result) != ESP_OK);
}
static void failures(void)
{
    unsigned char data[4096] = {0}, output[8192];
    sink_t sink = {.bytes = output, .capacity = sizeof(output)};
    claw_im_wechat_cipher_handle_t c = create(false, 32, &sink);
    assert(claw_im_wechat_cipher_finish(c) == ESP_ERR_INVALID_SIZE && !sink.calls);
    claw_im_wechat_cipher_delete(c);
    c = create(false, 32, &sink);
    assert(claw_im_wechat_cipher_update(c, data, 15) == ESP_OK);
    assert(claw_im_wechat_cipher_finish(c) == ESP_ERR_INVALID_SIZE && !sink.calls);
    claw_im_wechat_cipher_delete(c);
    // Encode invalid padding directly, independently of the production padding logic.
    esp_aes_context aes;
    esp_aes_init(&aes);
    assert(!esp_aes_setkey(&aes, key, 128));
    unsigned char invalid[16], ciphertext[16];
    for (int variant = 0; variant < 3; variant++) {
        memset(invalid, 0, sizeof(invalid));
        invalid[15] = variant == 0 ? 0 : variant == 1 ? 17 : 2;
        assert(!esp_aes_crypt_ecb(&aes, ESP_AES_ENCRYPT, invalid, ciphertext));
        c = create(false, 32, &sink);
        assert(claw_im_wechat_cipher_update(c, ciphertext, 16) == ESP_OK);
        assert(claw_im_wechat_cipher_finish(c) == ESP_ERR_INVALID_RESPONSE && !sink.calls);
        claw_im_wechat_cipher_delete(c);
    }
    esp_aes_free(&aes);
    c = create(true, 15, &sink);
    assert(claw_im_wechat_cipher_update(c, data, 16) == ESP_ERR_INVALID_SIZE);
    assert(claw_im_wechat_cipher_finish(c) == ESP_ERR_INVALID_SIZE && !sink.calls);
    claw_im_wechat_cipher_delete(c);
    for (int error = 1; error <= 3; error++) {
        sink.length = sink.calls = 0;
        sink.failure = error;
        stopped = false;
        now = 1000;
        c = create(true, sizeof(data), &sink);
        esp_err_t expected = error == 1 ? ESP_FAIL : error == 2 ? CLAW_IM_ERR_CANCELLED : ESP_ERR_TIMEOUT;
        assert(claw_im_wechat_cipher_update(c, data, sizeof(data)) == expected);
        assert(claw_im_wechat_cipher_finish(c) == expected && sink.calls == 1);
        claw_im_wechat_cipher_delete(c);
    }
    stopped = false;
    now = 1000;
    sink.failure = 0;
    c = create(true, sizeof(data), &sink);
    aes_failure = 2;
    assert(claw_im_wechat_cipher_update(c, data, 16) == ESP_FAIL && claw_im_wechat_cipher_finish(c) == ESP_FAIL);
    claw_im_wechat_cipher_delete(c);
    aes_failure = 0;
    claw_im_wechat_cipher_config_t config = {.key = key, .write = write_bytes, .write_ctx = &sink};
    fail_allocation = true;
    c = (void *)1;
    assert(claw_im_wechat_cipher_create(&config, &c) == ESP_ERR_NO_MEM && !c);
    fail_allocation = false;
    aes_failure = 1;
    assert(claw_im_wechat_cipher_create(&config, &c) == ESP_FAIL && !c);
    aes_failure = 0;
    config.max_plaintext_bytes = CLAW_IM_WECHAT_CRYPTO_MAX_BYTES + 1;
    assert(claw_im_wechat_cipher_create(&config, &c) == ESP_ERR_INVALID_ARG && !c);
}
static void nist(void)
{
    static const unsigned char plaintext[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                                0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    static const unsigned char expected[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
                                               0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    unsigned char output[32];
    sink_t sink = {.bytes = output, .capacity = sizeof(output)};
    claw_im_wechat_cipher_handle_t c = create(true, 16, &sink);
    assert(claw_im_wechat_cipher_update(c, plaintext, 16) == ESP_OK && claw_im_wechat_cipher_finish(c) == ESP_OK);
    assert(sink.length == 32 && !memcmp(output, expected, 16));
    claw_im_wechat_cipher_delete(c);
}
int main(void)
{
    keys();
    nist();
    const size_t lengths[] = {0, 1, 15, 16, 17, 1023, 1024, 1025, 200003};
    const size_t chunks[] = {1, 7, 16, 31, 1024, 4096};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(*lengths); i++)
        for (size_t j = 0; j < sizeof(chunks) / sizeof(*chunks); j++)
            roundtrip(lengths[i], chunks[j]);
    failures();
    puts("WeChat streaming cipher tests passed");
}
