/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "im_platform_mock.h"

#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "claw_test_runner.h"
#include "esp_rom_md5.h"
#include "freertos/task.h"
#include "psa/crypto.h"
#include "unity.h"

#define IM_MOCK_TASK_STACK 16384

static const im_http_mock_ops_t *s_http_ops;
static const im_ws_mock_ops_t *s_ws_ops;
static const im_wechat_backend_ops_t *s_wechat_backend_ops;
static const char *s_paths_root;
static int64_t (*s_time_fn)(void);
static uint32_t (*s_random_fn)(void);
static void (*s_fill_random_fn)(void *buf, size_t len);
static const char *(*s_err_name_fn)(esp_err_t err);
static ssize_t (*s_read_hook)(int fd, void *out, size_t n);
static bool (*s_task_gate)(const claw_task_config_t *config, TaskHandle_t *out);
static atomic_int s_aes_failure;

static _Thread_local int s_alloc_budget = -1;
static _Thread_local bool s_alloc_track_largest;
static _Thread_local bool s_alloc_failed;
static _Thread_local size_t s_alloc_largest;

static atomic_uint s_claw_task_count;
static SemaphoreHandle_t s_claw_task_sem;

void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t s);
void *__real_realloc(void *p, size_t n);
ssize_t __real_read(int fd, void *out, size_t n);
ssize_t __real___read_chk(int fd, void *out, size_t n, size_t buflen);
int __real_open(const char *path, int flags, ...);
int64_t __real_esp_timer_get_time(void);
uint32_t __real_esp_random(void);
void __real_esp_fill_random(void *buf, size_t len);
const char *__real_esp_err_to_name(esp_err_t err);
const char *__real_claw_paths_get(claw_path_root_t root);
BaseType_t __real_claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out);
void __real_claw_task_delete(TaskHandle_t task);
psa_status_t __real_psa_crypto_init(void);
psa_status_t __real_psa_import_key(const psa_key_attributes_t *attributes, const uint8_t *data, size_t length,
                                   mbedtls_svc_key_id_t *key);
psa_status_t __real_psa_cipher_encrypt_setup(psa_cipher_operation_t *operation, mbedtls_svc_key_id_t key,
                                             psa_algorithm_t alg);
psa_status_t __real_psa_cipher_decrypt_setup(psa_cipher_operation_t *operation, mbedtls_svc_key_id_t key,
                                             psa_algorithm_t alg);
psa_status_t __real_psa_cipher_update(psa_cipher_operation_t *operation, const uint8_t *input, size_t input_length,
                                      uint8_t *output, size_t output_size, size_t *output_length);
psa_status_t __real_psa_cipher_abort(psa_cipher_operation_t *operation);
psa_status_t __real_psa_destroy_key(mbedtls_svc_key_id_t key);
esp_err_t __real_claw_im_wechat_api_poll(claw_im_wechat_api_handle_t api, const char *cursor, uint32_t timeout_ms,
                                         const claw_im_gateway_control_t *control, cJSON **out);
esp_err_t __real_claw_im_wechat_api_send_text(claw_im_wechat_api_handle_t api, const claw_im_gateway_message_t *message,
                                              const char *context_token);
esp_err_t __real_claw_im_wechat_api_send_image(claw_im_wechat_api_handle_t api, const claw_im_gateway_media_t *media,
                                               const char *context_token);
esp_err_t __real_claw_im_wechat_download_file(const claw_im_wechat_download_config_t *config, size_t *out_bytes);

static bool allow_alloc(size_t size)
{
    if (s_alloc_track_largest && size > s_alloc_largest) {
        s_alloc_largest = size;
    }
    if (s_alloc_budget < 0) {
        return true;
    }
    if (s_alloc_budget-- > 0) {
        return true;
    }
    s_alloc_failed = true;
    return false;
}

void *__wrap_malloc(size_t n)
{
    return allow_alloc(n) ? __real_malloc(n) : NULL;
}

void *__wrap_calloc(size_t n, size_t s)
{
    size_t total = s && n > SIZE_MAX / s ? SIZE_MAX : n * s;
    return allow_alloc(total) ? __real_calloc(n, s) : NULL;
}

void *__wrap_realloc(void *p, size_t n)
{
    return allow_alloc(n) ? __real_realloc(p, n) : NULL;
}

ssize_t __wrap_read(int fd, void *out, size_t n)
{
    if (s_read_hook) {
        return s_read_hook(fd, out, n);
    }
    return __real_read(fd, out, n);
}

ssize_t __wrap___read_chk(int fd, void *out, size_t n, size_t buflen)
{
    if (s_read_hook) {
        return s_read_hook(fd, out, n);
    }
    return __real___read_chk(fd, out, n, buflen);
}

int __wrap_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    int prev = im_mock_alloc_set_budget(-1);
    int fd = (flags & O_CREAT) ? __real_open(path, flags, mode) : __real_open(path, flags);
    im_mock_alloc_set_budget(prev);
    return fd;
}

int64_t __wrap_esp_timer_get_time(void)
{
    if (s_time_fn) {
        return s_time_fn();
    }
    return __real_esp_timer_get_time();
}

uint32_t __wrap_esp_random(void)
{
    if (s_random_fn) {
        return s_random_fn();
    }
    return __real_esp_random();
}

void __wrap_esp_fill_random(void *buf, size_t len)
{
    if (s_fill_random_fn) {
        s_fill_random_fn(buf, len);
        return;
    }
    __real_esp_fill_random(buf, len);
}

const char *__wrap_esp_err_to_name(esp_err_t err)
{
    if (s_err_name_fn) {
        return s_err_name_fn(err);
    }
    return __real_esp_err_to_name(err);
}

const char *__wrap_claw_paths_get(claw_path_root_t root)
{
    if (s_paths_root) {
        (void)root;
        return s_paths_root;
    }
    return __real_claw_paths_get(root);
}

typedef struct {
    TaskFunction_t fn;
    void *arg;
} claw_task_trampoline_t;

static void claw_task_entry(void *raw)
{
    claw_task_trampoline_t t = *(claw_task_trampoline_t *)raw;
    free(raw);
    t.fn(t.arg);
}

BaseType_t __wrap_claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    if (s_task_gate && !s_task_gate(config, out)) {
        return 0;
    }
    claw_task_trampoline_t *t = __real_malloc(sizeof(*t));
    if (!t) {
        return 0;
    }
    t->fn = fn;
    t->arg = arg;
    atomic_fetch_add(&s_claw_task_count, 1);
    BaseType_t ok = __real_claw_task_create(config, claw_task_entry, t, out);
    if (ok != pdPASS) {
        atomic_fetch_sub(&s_claw_task_count, 1);
        free(t);
        t = NULL;
    }
    return ok;
}

void __wrap_claw_task_delete(TaskHandle_t task)
{
    atomic_fetch_sub(&s_claw_task_count, 1);
    if (s_claw_task_sem) {
        xSemaphoreGive(s_claw_task_sem);
    }
    __real_claw_task_delete(task);
}

psa_status_t __wrap_psa_crypto_init(void)
{
    int prev = im_mock_alloc_set_budget(-1);
    psa_status_t status = __real_psa_crypto_init();
    im_mock_alloc_set_budget(prev);
    return status;
}

psa_status_t __wrap_psa_import_key(const psa_key_attributes_t *attributes, const uint8_t *data, size_t length,
                                   mbedtls_svc_key_id_t *key)
{
    if (atomic_load(&s_aes_failure) == 1) {
        return PSA_ERROR_HARDWARE_FAILURE;
    }
    int prev = im_mock_alloc_set_budget(-1);
    psa_status_t status = __real_psa_import_key(attributes, data, length, key);
    im_mock_alloc_set_budget(prev);
    return status;
}

psa_status_t __wrap_psa_cipher_encrypt_setup(psa_cipher_operation_t *operation, mbedtls_svc_key_id_t key,
                                             psa_algorithm_t alg)
{
    int prev = im_mock_alloc_set_budget(-1);
    psa_status_t status = __real_psa_cipher_encrypt_setup(operation, key, alg);
    im_mock_alloc_set_budget(prev);
    return status;
}

psa_status_t __wrap_psa_cipher_decrypt_setup(psa_cipher_operation_t *operation, mbedtls_svc_key_id_t key,
                                             psa_algorithm_t alg)
{
    int prev = im_mock_alloc_set_budget(-1);
    psa_status_t status = __real_psa_cipher_decrypt_setup(operation, key, alg);
    im_mock_alloc_set_budget(prev);
    return status;
}

psa_status_t __wrap_psa_cipher_update(psa_cipher_operation_t *operation, const uint8_t *input, size_t input_length,
                                      uint8_t *output, size_t output_size, size_t *output_length)
{
    if (atomic_load(&s_aes_failure) == 2) {
        return PSA_ERROR_HARDWARE_FAILURE;
    }
    int prev = im_mock_alloc_set_budget(-1);
    psa_status_t status = __real_psa_cipher_update(operation, input, input_length, output, output_size, output_length);
    im_mock_alloc_set_budget(prev);
    return status;
}

psa_status_t __wrap_psa_cipher_abort(psa_cipher_operation_t *operation)
{
    int prev = im_mock_alloc_set_budget(-1);
    psa_status_t status = __real_psa_cipher_abort(operation);
    im_mock_alloc_set_budget(prev);
    return status;
}

psa_status_t __wrap_psa_destroy_key(mbedtls_svc_key_id_t key)
{
    int prev = im_mock_alloc_set_budget(-1);
    psa_status_t status = __real_psa_destroy_key(key);
    im_mock_alloc_set_budget(prev);
    return status;
}

esp_http_client_handle_t __wrap_esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(s_http_ops && s_http_ops->init);
    return s_http_ops->init(config);
}

esp_err_t __wrap_esp_http_client_cleanup(esp_http_client_handle_t client)
{
    if (!s_http_ops || !s_http_ops->cleanup) {
        return ESP_OK;
    }
    return s_http_ops->cleanup(client);
}

esp_err_t __wrap_esp_http_client_close(esp_http_client_handle_t client)
{
    if (!s_http_ops || !s_http_ops->close) {
        return ESP_OK;
    }
    return s_http_ops->close(client);
}

esp_err_t __wrap_esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout_ms)
{
    if (!s_http_ops || !s_http_ops->set_timeout_ms) {
        return ESP_OK;
    }
    return s_http_ops->set_timeout_ms(client, timeout_ms);
}

esp_err_t __wrap_esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value)
{
    if (!s_http_ops || !s_http_ops->set_header) {
        return ESP_OK;
    }
    return s_http_ops->set_header(client, key, value);
}

esp_err_t __wrap_esp_http_client_set_post_field(esp_http_client_handle_t client, const char *data, int len)
{
    assert(s_http_ops && s_http_ops->set_post_field);
    return s_http_ops->set_post_field(client, data, len);
}

esp_err_t __wrap_esp_http_client_perform(esp_http_client_handle_t client)
{
    assert(s_http_ops && s_http_ops->perform);
    return s_http_ops->perform(client);
}

int __wrap_esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    assert(s_http_ops && s_http_ops->get_status_code);
    return s_http_ops->get_status_code(client);
}

esp_err_t __wrap_esp_http_client_open(esp_http_client_handle_t client, int write_len)
{
    assert(s_http_ops && s_http_ops->open);
    return s_http_ops->open(client, write_len);
}

int __wrap_esp_http_client_write(esp_http_client_handle_t client, const char *buffer, int len)
{
    assert(s_http_ops && s_http_ops->write);
    return s_http_ops->write(client, buffer, len);
}

int64_t __wrap_esp_http_client_fetch_headers(esp_http_client_handle_t client)
{
    assert(s_http_ops && s_http_ops->fetch_headers);
    return s_http_ops->fetch_headers(client);
}

int __wrap_esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len)
{
    assert(s_http_ops && s_http_ops->read);
    return s_http_ops->read(client, buffer, len);
}

bool __wrap_esp_http_client_is_complete_data_received(esp_http_client_handle_t client)
{
    if (s_http_ops && s_http_ops->is_complete) {
        return s_http_ops->is_complete(client);
    }
    return true;
}

esp_websocket_client_handle_t __wrap_esp_websocket_client_init(const esp_websocket_client_config_t *config)
{
    assert(s_ws_ops && s_ws_ops->init);
    return s_ws_ops->init(config);
}

esp_err_t __wrap_esp_websocket_register_events(esp_websocket_client_handle_t client, esp_websocket_event_id_t event,
                                               esp_event_handler_t event_handler, void *event_handler_arg)
{
    assert(s_ws_ops && s_ws_ops->register_events);
    return s_ws_ops->register_events(client, event, event_handler, event_handler_arg);
}

esp_err_t __wrap_esp_websocket_client_start(esp_websocket_client_handle_t client)
{
    assert(s_ws_ops && s_ws_ops->start);
    return s_ws_ops->start(client);
}

int __wrap_esp_websocket_client_send_bin(esp_websocket_client_handle_t client, const char *data, int len, TickType_t timeout)
{
    assert(s_ws_ops && s_ws_ops->send_bin);
    return s_ws_ops->send_bin(client, data, len, timeout);
}

int __wrap_esp_websocket_client_send_text(esp_websocket_client_handle_t client, const char *data, int len, TickType_t timeout)
{
    assert(s_ws_ops && s_ws_ops->send_text);
    return s_ws_ops->send_text(client, data, len, timeout);
}

esp_err_t __wrap_esp_websocket_client_destroy(esp_websocket_client_handle_t client)
{
    assert(s_ws_ops && s_ws_ops->destroy);
    return s_ws_ops->destroy(client);
}

esp_err_t __wrap_claw_im_wechat_api_poll(claw_im_wechat_api_handle_t api, const char *cursor, uint32_t timeout_ms,
                                         const claw_im_gateway_control_t *control, cJSON **out)
{
    if (s_wechat_backend_ops && s_wechat_backend_ops->poll) {
        return s_wechat_backend_ops->poll(api, cursor, timeout_ms, control, out);
    }
    return __real_claw_im_wechat_api_poll(api, cursor, timeout_ms, control, out);
}

esp_err_t __wrap_claw_im_wechat_api_send_text(claw_im_wechat_api_handle_t api, const claw_im_gateway_message_t *message,
                                              const char *context_token)
{
    if (s_wechat_backend_ops && s_wechat_backend_ops->send_text) {
        return s_wechat_backend_ops->send_text(api, message, context_token);
    }
    return __real_claw_im_wechat_api_send_text(api, message, context_token);
}

esp_err_t __wrap_claw_im_wechat_api_send_image(claw_im_wechat_api_handle_t api, const claw_im_gateway_media_t *media,
                                               const char *context_token)
{
    if (s_wechat_backend_ops && s_wechat_backend_ops->send_image) {
        return s_wechat_backend_ops->send_image(api, media, context_token);
    }
    return __real_claw_im_wechat_api_send_image(api, media, context_token);
}

esp_err_t __wrap_claw_im_wechat_download_file(const claw_im_wechat_download_config_t *config, size_t *out_bytes)
{
    if (s_wechat_backend_ops && s_wechat_backend_ops->download_file) {
        return s_wechat_backend_ops->download_file(config, out_bytes);
    }
    return __real_claw_im_wechat_download_file(config, out_bytes);
}

void im_mock_set_http_ops(const im_http_mock_ops_t *ops)
{
    s_http_ops = ops;
}

void im_mock_set_ws_ops(const im_ws_mock_ops_t *ops)
{
    s_ws_ops = ops;
}

void im_mock_set_wechat_backend_ops(const im_wechat_backend_ops_t *ops)
{
    s_wechat_backend_ops = ops;
}

void im_mock_set_paths_root(const char *root)
{
    s_paths_root = root;
}

void im_mock_set_time_fn(int64_t (*fn)(void))
{
    s_time_fn = fn;
}

void im_mock_set_random_fn(uint32_t (*fn)(void))
{
    s_random_fn = fn;
}

void im_mock_set_fill_random_fn(void (*fn)(void *buf, size_t len))
{
    s_fill_random_fn = fn;
}

void im_mock_set_err_name_fn(const char *(*fn)(esp_err_t err))
{
    s_err_name_fn = fn;
}

void im_mock_set_read_hook(ssize_t (*fn)(int fd, void *out, size_t n))
{
    s_read_hook = fn;
}

void im_mock_set_task_gate(bool (*allow_create)(const claw_task_config_t *config, TaskHandle_t *out))
{
    s_task_gate = allow_create;
}

void im_mock_set_aes_failure(int failure_mode)
{
    atomic_store(&s_aes_failure, failure_mode);
}

void im_mock_alloc_reset(void)
{
    s_alloc_budget = -1;
    s_alloc_track_largest = false;
    s_alloc_failed = false;
    s_alloc_largest = 0;
}

bool im_mock_alloc_set_track_largest(bool track)
{
    bool prev = s_alloc_track_largest;
    s_alloc_track_largest = track;
    return prev;
}

int im_mock_alloc_set_budget(int budget)
{
    int prev = s_alloc_budget;
    s_alloc_budget = budget;
    return prev;
}

void im_mock_alloc_start_budget(int budget)
{
    s_alloc_failed = false;
    s_alloc_budget = budget;
}

bool im_mock_alloc_failed(void)
{
    return s_alloc_failed;
}

size_t im_mock_alloc_largest(void)
{
    return s_alloc_largest;
}

void *im_mock_real_malloc(size_t size)
{
    return __real_malloc(size);
}

void im_mock_real_free(void *ptr)
{
    free(ptr);
}

ssize_t im_mock_real_read(int fd, void *out, size_t n)
{
    return __real_read(fd, out, n);
}

static void task_entry(void *arg)
{
    im_mock_task_t *task = arg;
    task->fn(task->arg);
    xSemaphoreGive(task->done);
    vTaskDelete(NULL);
}

void im_mock_task_start(im_mock_task_t *task, void (*fn)(void *arg), void *arg)
{
    task->fn = fn;
    task->arg = arg;
    task->done = xSemaphoreCreateBinaryStatic(&task->done_storage);
    TEST_ASSERT_NOT_NULL(task->done);
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(task_entry, "im_plat_task", IM_MOCK_TASK_STACK, task, uxTaskPriorityGet(NULL), NULL));
}

void im_mock_task_join(im_mock_task_t *task)
{
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(task->done, portMAX_DELAY));
    vSemaphoreDelete(task->done);
    task->done = NULL;
}

void im_mock_wait_claw_tasks(void)
{
    for (unsigned i = 0; i < 5000 && atomic_load(&s_claw_task_count) > 0; ++i) {
        if (s_claw_task_sem) {
            xSemaphoreTake(s_claw_task_sem, pdMS_TO_TICKS(1));
        } else {
            vTaskDelay(1);
        }
    }
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_claw_task_count));
}

unsigned im_mock_claw_task_count(void)
{
    return atomic_load(&s_claw_task_count);
}

void im_mock_aes128_ecb_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    assert(psa_crypto_init() == PSA_SUCCESS);
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_ECB_NO_PADDING);
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, 128);
    mbedtls_svc_key_id_t key_id = PSA_KEY_ID_NULL;
    assert(__real_psa_import_key(&attr, key, 16, &key_id) == PSA_SUCCESS);
    psa_reset_key_attributes(&attr);

    psa_cipher_operation_t op = psa_cipher_operation_init();
    assert(psa_cipher_encrypt_setup(&op, key_id, PSA_ALG_ECB_NO_PADDING) == PSA_SUCCESS);
    size_t out_len = 0;
    assert(__real_psa_cipher_update(&op, in, 16, out, 16, &out_len) == PSA_SUCCESS && out_len == 16);
    size_t finish_len = 0;
    assert(psa_cipher_finish(&op, out + out_len, 0, &finish_len) == PSA_SUCCESS);
    psa_destroy_key(key_id);
}

void im_mock_aes128_ecb_pkcs7_encrypt(const uint8_t key[16], const uint8_t *in, size_t in_len,
                                      uint8_t *out, size_t *out_len)
{
    size_t full_blocks = in_len / 16;
    for (size_t i = 0; i < full_blocks; ++i) {
        im_mock_aes128_ecb_block(key, in + i * 16, out + i * 16);
    }
    uint8_t last_block[16];
    size_t rem = in_len % 16;
    uint8_t pad = (uint8_t)(16 - rem);
    if (rem > 0) {
        memcpy(last_block, in + full_blocks * 16, rem);
    }
    memset(last_block + rem, pad, pad);
    im_mock_aes128_ecb_block(key, last_block, out + full_blocks * 16);
    *out_len = (full_blocks + 1) * 16;
}

void im_mock_md5(const uint8_t *in, size_t len, uint8_t digest[16])
{
    md5_context_t ctx;
    esp_rom_md5_init(&ctx);
    esp_rom_md5_update(&ctx, in, (uint32_t)len);
    esp_rom_md5_final(digest, &ctx);
}

void claw_test_case_setup(void)
{
    im_mock_alloc_reset();
    im_mock_set_http_ops(NULL);
    im_mock_set_ws_ops(NULL);
    im_mock_set_wechat_backend_ops(NULL);
    im_mock_set_paths_root(NULL);
    im_mock_set_time_fn(NULL);
    im_mock_set_random_fn(NULL);
    im_mock_set_fill_random_fn(NULL);
    im_mock_set_err_name_fn(NULL);
    im_mock_set_read_hook(NULL);
    im_mock_set_task_gate(NULL);
    im_mock_set_aes_failure(0);
    if (!s_claw_task_sem) {
        s_claw_task_sem = xSemaphoreCreateCounting(128, 0);
        TEST_ASSERT_NOT_NULL(s_claw_task_sem);
    }
    while (xSemaphoreTake(s_claw_task_sem, 0) == pdTRUE) {
    }
}

void claw_test_case_teardown(void)
{
    im_mock_alloc_reset();
    im_mock_set_http_ops(NULL);
    im_mock_set_ws_ops(NULL);
    im_mock_set_wechat_backend_ops(NULL);
    im_mock_set_paths_root(NULL);
    im_mock_set_time_fn(NULL);
    im_mock_set_random_fn(NULL);
    im_mock_set_fill_random_fn(NULL);
    im_mock_set_err_name_fn(NULL);
    im_mock_set_read_hook(NULL);
    im_mock_set_task_gate(NULL);
    im_mock_set_aes_failure(0);
    im_mock_wait_claw_tasks();
}
