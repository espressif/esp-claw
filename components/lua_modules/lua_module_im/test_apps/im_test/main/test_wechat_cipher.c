/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// WeChat streaming AES-128-ECB/PKCS#7 on the target's PSA driver, checked against a NIST vector.
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "psa/crypto.h"
#include "unity.h"
#include "wechat_cipher.h"

#define CIPHER_SINK_CHUNK     1024
#define CIPHER_DEADLINE_US    60000000
#define CIPHER_FAILURE_BYTES  4096
#define CIPHER_MAX_ROUNDTRIP  200003

enum { SINK_OK, SINK_FAIL, SINK_STOP, SINK_EXPIRE };
enum { AES_OK, AES_FAIL_IMPORT, AES_FAIL_UPDATE };

typedef struct {
    unsigned char *bytes;
    size_t length, capacity, calls;
    int failure;
} sink_t;

static const unsigned char s_key[CLAW_IM_WECHAT_AES_BYTES] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
static bool s_stopped;
static claw_im_gateway_control_t s_control;
static atomic_int s_aes_failure;
static TaskHandle_t s_fail_calloc_task;

void *__real_calloc(size_t count, size_t size);
void *__wrap_calloc(size_t count, size_t size)
{
    // Only the case's own task sees the failure; other tasks keep allocating normally.
    if (s_fail_calloc_task && s_fail_calloc_task == xTaskGetCurrentTaskHandle()) {
        return NULL;
    }
    return __real_calloc(count, size);
}

psa_status_t __real_psa_import_key(const psa_key_attributes_t *attributes, const uint8_t *data, size_t length, mbedtls_svc_key_id_t *key);
psa_status_t __wrap_psa_import_key(const psa_key_attributes_t *attributes, const uint8_t *data, size_t length, mbedtls_svc_key_id_t *key)
{
    if (atomic_load(&s_aes_failure) == AES_FAIL_IMPORT) {
        return PSA_ERROR_HARDWARE_FAILURE;
    }
    return __real_psa_import_key(attributes, data, length, key);
}

psa_status_t __real_psa_cipher_update(psa_cipher_operation_t *operation, const uint8_t *input, size_t input_length, uint8_t *output,
                                      size_t output_size, size_t *output_length);
psa_status_t __wrap_psa_cipher_update(psa_cipher_operation_t *operation, const uint8_t *input, size_t input_length, uint8_t *output,
                                      size_t output_size, size_t *output_length)
{
    if (atomic_load(&s_aes_failure) == AES_FAIL_UPDATE) {
        return PSA_ERROR_HARDWARE_FAILURE;
    }
    return __real_psa_cipher_update(operation, input, input_length, output, output_size, output_length);
}

static bool cancelled(void *ctx)
{
    (void)ctx;
    return s_stopped;
}

static void reset_control(void)
{
    s_stopped = false;
    s_control = (claw_im_gateway_control_t) {
        .stop_requested = cancelled, .deadline_us = esp_timer_get_time() + CIPHER_DEADLINE_US
    };
}

// Runs inside cipher calls on the Unity task; assert() keeps the sink independent of Unity state.
static esp_err_t write_bytes(const unsigned char *bytes, size_t length, void *ctx)
{
    sink_t *sink = ctx;
    assert(length > 0 && length <= CIPHER_SINK_CHUNK && length <= sink->capacity - sink->length);
    sink->calls++;
    if (sink->failure == SINK_FAIL) {
        return ESP_FAIL;
    }
    memcpy(sink->bytes + sink->length, bytes, length);
    sink->length += length;
    if (sink->failure == SINK_STOP) {
        s_stopped = true;
    }
    if (sink->failure == SINK_EXPIRE) {
        s_control.deadline_us = esp_timer_get_time() - 1;
    }
    return ESP_OK;
}

static claw_im_wechat_cipher_handle_t create(bool encrypt, size_t maximum, sink_t *sink)
{
    const claw_im_wechat_cipher_config_t config = {
        .key = s_key, .encrypt = encrypt, .max_plaintext_bytes = maximum, .control = &s_control, .write = write_bytes, .write_ctx = sink
    };
    claw_im_wechat_cipher_handle_t cipher = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_cipher_create(&config, &cipher));
    return cipher;
}

// Independent single-shot ECB over input that the test pads itself.
static void encrypt_blocks(const unsigned char *input, size_t length, unsigned char *out)
{
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_crypto_init());
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attributes, PSA_ALG_ECB_NO_PADDING);
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attributes, PSA_BYTES_TO_BITS(sizeof(s_key)));
    psa_key_id_t key = PSA_KEY_ID_NULL;
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_import_key(&attributes, s_key, sizeof(s_key), &key));
    size_t produced = 0;
    psa_status_t status = psa_cipher_encrypt(key, PSA_ALG_ECB_NO_PADDING, input, length, out, length, &produced);
    psa_destroy_key(key);
    TEST_ASSERT_EQUAL(PSA_SUCCESS, status);
    TEST_ASSERT_EQUAL(length, produced);
}

static unsigned char *encrypt_reference(const unsigned char *input, size_t length, size_t *out_length)
{
    size_t padding = CLAW_IM_WECHAT_AES_BYTES - length % CLAW_IM_WECHAT_AES_BYTES;
    *out_length = length + padding;
    unsigned char *padded = malloc(*out_length), *out = malloc(*out_length);
    TEST_ASSERT_NOT_NULL(padded);
    TEST_ASSERT_NOT_NULL(out);
    memcpy(padded, input, length);
    memset(padded + length, (int)padding, padding);
    encrypt_blocks(padded, *out_length, out);
    free(padded);
    return out;
}

static void feed(claw_im_wechat_cipher_handle_t cipher, const unsigned char *bytes, size_t length, size_t chunk)
{
    for (size_t offset = 0; offset < length;) {
        size_t n = length - offset < chunk ? length - offset : chunk;
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_cipher_update(cipher, bytes + offset, n));
        offset += n;
    }
}

static void roundtrip(size_t length, size_t chunk)
{
    unsigned char *plain = malloc(length + 1), *encrypted = malloc(length + 2 * CLAW_IM_WECHAT_AES_BYTES),
                   *decoded = malloc(length + CLAW_IM_WECHAT_AES_BYTES);
    TEST_ASSERT_NOT_NULL(plain);
    TEST_ASSERT_NOT_NULL(encrypted);
    TEST_ASSERT_NOT_NULL(decoded);
    for (size_t i = 0; i < length; i++) {
        plain[i] = i % 251;
    }
    sink_t encryption = {.bytes = encrypted, .capacity = length + 2 * CLAW_IM_WECHAT_AES_BYTES};
    claw_im_wechat_cipher_handle_t c = create(true, length ? length : 1, &encryption);
    feed(c, plain, length, chunk);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_cipher_finish(c));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_cipher_finish(c));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_cipher_update(c, NULL, 0));
    claw_im_wechat_cipher_delete(c);
    size_t reference_length = 0;
    unsigned char *reference = encrypt_reference(plain, length, &reference_length);
    TEST_ASSERT_EQUAL(reference_length, encryption.length);
    TEST_ASSERT_EQUAL_MEMORY(reference, encrypted, reference_length);
    free(reference);
    sink_t decryption = {.bytes = decoded, .capacity = length + CLAW_IM_WECHAT_AES_BYTES};
    c = create(false, length ? length : 1, &decryption);
    feed(c, encrypted, encryption.length, chunk);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_cipher_finish(c));
    TEST_ASSERT_EQUAL(length, decryption.length);
    if (length) {
        TEST_ASSERT_EQUAL_MEMORY(plain, decoded, length);
    }
    claw_im_wechat_cipher_delete(c);
    free(plain);
    free(encrypted);
    free(decoded);
}

TEST_CASE("wechat cipher matches the NIST AES-128 vector and round-trips every chunking", "[im][wechat]")
{
    reset_control();
    static const unsigned char plaintext[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    static const unsigned char expected[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    unsigned char output[2 * CLAW_IM_WECHAT_AES_BYTES];
    sink_t sink = {.bytes = output, .capacity = sizeof(output)};
    claw_im_wechat_cipher_handle_t c = create(true, sizeof(plaintext), &sink);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_cipher_update(c, plaintext, sizeof(plaintext)));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_cipher_finish(c));
    TEST_ASSERT_EQUAL(sizeof(output), sink.length);
    TEST_ASSERT_EQUAL_MEMORY(expected, output, sizeof(expected));
    claw_im_wechat_cipher_delete(c);
    const size_t lengths[] = {0, 1, 15, 16, 17, 1023, 1024, 1025, CIPHER_MAX_ROUNDTRIP};
    const size_t chunks[] = {1, 7, 16, 31, 1024, 4096};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(*lengths); i++) {
        for (size_t j = 0; j < sizeof(chunks) / sizeof(*chunks); j++) {
            roundtrip(lengths[i], chunks[j]);
        }
    }
}

TEST_CASE("wechat keys decode only exact hex and Base64 forms", "[im][wechat]")
{
    unsigned char result[CLAW_IM_WECHAT_AES_BYTES];
    const char *hex = "000102030405060708090a0b0c0d0e0f";
    // Deliberately not NUL-terminated: the production parser must obey the byte length.
    char *raw = malloc(32);
    TEST_ASSERT_NOT_NULL(raw);
    memcpy(raw, hex, 32);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_key_decode_hex(raw, 32, result));
    TEST_ASSERT_EQUAL_MEMORY(s_key, result, sizeof(s_key));
    free(raw);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_wechat_key_decode_hex("1z0102030405060708090a0b0c0d0e0f", 32, result));
    for (size_t i = 0; i < sizeof(result); i++) {
        TEST_ASSERT_EQUAL(0, result[i]);
    }
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_key_decode("AAECAwQFBgcICQoLDA0ODw==", result));
    TEST_ASSERT_EQUAL_MEMORY(s_key, result, sizeof(s_key));
    unsigned char encoded[64];
    size_t length;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(encoded, sizeof(encoded), &length, (const unsigned char *)hex, 32));
    encoded[length] = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_key_decode((const char *)encoded, result));
    TEST_ASSERT_EQUAL_MEMORY(s_key, result, sizeof(s_key));
    const char *invalid[] = {"", "AAECAwQFBgcICQoLDA0ODw= ", "AAAAAAAAAAAAAAAAAAAAAA=A", "AAAAAAAAAAAAAAAAAAAA====",
                             "AAECAwQFBgcICQoLDA0ODx==", "not-base64-key-string!!!!"
                            };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_wechat_key_decode(invalid[i], result));
    }
}

TEST_CASE("wechat cipher rejects bad padding and stops on sink, control and AES failures", "[im][wechat]")
{
    reset_control();
    static unsigned char data[CIPHER_FAILURE_BYTES], output[2 * CIPHER_FAILURE_BYTES];
    memset(data, 0, sizeof(data));
    sink_t sink = {.bytes = output, .capacity = sizeof(output)};
    claw_im_wechat_cipher_handle_t c = create(false, 32, &sink);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_wechat_cipher_finish(c));
    TEST_ASSERT_EQUAL(0, sink.calls);
    claw_im_wechat_cipher_delete(c);
    c = create(false, 32, &sink);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_cipher_update(c, data, CLAW_IM_WECHAT_AES_BYTES - 1));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_wechat_cipher_finish(c));
    TEST_ASSERT_EQUAL(0, sink.calls);
    claw_im_wechat_cipher_delete(c);
    // Encode invalid padding directly, independently of the production padding logic.
    unsigned char invalid[CLAW_IM_WECHAT_AES_BYTES], ciphertext[CLAW_IM_WECHAT_AES_BYTES];
    for (int variant = 0; variant < 3; variant++) {
        memset(invalid, 0, sizeof(invalid));
        invalid[sizeof(invalid) - 1] = variant == 0 ? 0 : variant == 1 ? CLAW_IM_WECHAT_AES_BYTES + 1 : 2;
        encrypt_blocks(invalid, sizeof(invalid), ciphertext);
        c = create(false, 32, &sink);
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_cipher_update(c, ciphertext, sizeof(ciphertext)));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, claw_im_wechat_cipher_finish(c));
        TEST_ASSERT_EQUAL(0, sink.calls);
        claw_im_wechat_cipher_delete(c);
    }
    c = create(true, CLAW_IM_WECHAT_AES_BYTES - 1, &sink);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_wechat_cipher_update(c, data, CLAW_IM_WECHAT_AES_BYTES));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_wechat_cipher_finish(c));
    TEST_ASSERT_EQUAL(0, sink.calls);
    claw_im_wechat_cipher_delete(c);
    const esp_err_t expected[] = {[SINK_FAIL] = ESP_FAIL, [SINK_STOP] = CLAW_IM_ERR_CANCELLED, [SINK_EXPIRE] = ESP_ERR_TIMEOUT};
    for (int failure = SINK_FAIL; failure <= SINK_EXPIRE; failure++) {
        reset_control();
        sink.length = sink.calls = 0;
        sink.failure = failure;
        c = create(true, sizeof(data), &sink);
        TEST_ASSERT_EQUAL(expected[failure], claw_im_wechat_cipher_update(c, data, sizeof(data)));
        TEST_ASSERT_EQUAL(expected[failure], claw_im_wechat_cipher_finish(c));
        TEST_ASSERT_EQUAL(1, sink.calls);
        claw_im_wechat_cipher_delete(c);
    }
    reset_control();
    sink.failure = SINK_OK;
    c = create(true, sizeof(data), &sink);
    atomic_store(&s_aes_failure, AES_FAIL_UPDATE);
    esp_err_t update = claw_im_wechat_cipher_update(c, data, CLAW_IM_WECHAT_AES_BYTES);
    esp_err_t finish = claw_im_wechat_cipher_finish(c);
    atomic_store(&s_aes_failure, AES_OK);
    claw_im_wechat_cipher_delete(c);
    TEST_ASSERT_EQUAL(ESP_FAIL, update);
    TEST_ASSERT_EQUAL(ESP_FAIL, finish);
    claw_im_wechat_cipher_config_t config = {.key = s_key, .write = write_bytes, .write_ctx = &sink};
    c = (void *)1;
    s_fail_calloc_task = xTaskGetCurrentTaskHandle();
    esp_err_t err = claw_im_wechat_cipher_create(&config, &c);
    s_fail_calloc_task = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, err);
    TEST_ASSERT_NULL(c);
    atomic_store(&s_aes_failure, AES_FAIL_IMPORT);
    err = claw_im_wechat_cipher_create(&config, &c);
    atomic_store(&s_aes_failure, AES_OK);
    TEST_ASSERT_EQUAL(ESP_FAIL, err);
    TEST_ASSERT_NULL(c);
    config.max_plaintext_bytes = CLAW_IM_WECHAT_CRYPTO_MAX_BYTES + 1;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_cipher_create(&config, &c));
    TEST_ASSERT_NULL(c);
}
