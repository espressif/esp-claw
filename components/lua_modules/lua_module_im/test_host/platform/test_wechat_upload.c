/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_upload.h"
#include "wechat_cipher.h"
#include "esp_http_client.h"
#include <openssl/evp.h>
#include <assert.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
static int budget = -1, active, calls, responses, mode, read_calls, read_failure;
static bool allocation_failed, cancelled, changed;
static size_t largest, read_chunk;
static int64_t now = 1000000;
static char path[256];
static unsigned char *plain, *expected;
static size_t plain_size, expected_size;
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t s);
void *__real_realloc(void *p, size_t n);
ssize_t __real_read(int fd, void *out, size_t n);
static bool allocation(size_t n)
{
    if (n > largest) {
        largest = n;
    }
    if (budget < 0) {
        return true;
    }
    if (budget--) {
        return true;
    }
    allocation_failed = true;
    return false;
}

void *__wrap_malloc(size_t n)
{
    return allocation(n) ? __real_malloc(n) : NULL;
}

void *__wrap_calloc(size_t n, size_t s)
{
    return allocation(n * s) ? __real_calloc(n, s) : NULL;
}

void *__wrap_realloc(void *p, size_t n)
{
    return allocation(n) ? __real_realloc(p, n) : NULL;
}

ssize_t __wrap_read(int fd, void *out, size_t n)
{
    if (read_failure && ++read_calls == read_failure) {
        return -1;
    }
    if (read_chunk && n > read_chunk) {
        n = read_chunk;
    }
    return __real_read(fd, out, n);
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

void esp_fill_random(void *bytes, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        ((unsigned char *)bytes)[i] = i + 1;
    }
}

static bool stop(void *ctx)
{
    (void)ctx;
    return cancelled;
}

static const claw_im_gateway_control_t control = {.stop_requested = stop};
enum { GOOD, BAD_STATUS, MISSING_PARAM, WRITE_FAIL, CANCEL_WRITE, EXPIRE_WRITE, BODY_LIMIT, GROW_WRITE };
struct host_http_t {
    esp_http_client_config_t config;
    size_t written, received;
    bool complete, closed;
};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c)
{
    assert(c->disable_auto_redirect && c->crt_bundle_attach && c->timeout_ms > 0 && c->timeout_ms <= 2000);
    assert(!strcmp(c->url, "https://cdn.test/upload"));
    esp_http_client_handle_t h = __real_calloc(1, sizeof(*h));
    assert(h);
    h->config = *c;
    active++;
    return h;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t h)
{
    active--;
    free(h);
    return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t h)
{
    h->closed = true;
    return ESP_OK;
}

esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t h, int ms)
{
    (void)h;
    assert(ms > 0 && ms <= 2000);
    return ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t h, const char *key, const char *value)
{
    (void)h;
    assert(!strcmp(key, "Content-Type") && !strcmp(value, "application/octet-stream"));
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t h, int size)
{
    (void)h;
    assert((size_t)size == expected_size);
    calls++;
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t h, const char *bytes, int size)
{
    assert(!h->closed && size > 0 && size <= 1024);
    if (mode == WRITE_FAIL) {
        return -1;
    }
    if (size > 37) {
        size = 37;
    }
    assert((size_t)size <= expected_size - h->written);
    if (!changed) {
        assert(!memcmp(bytes, expected + h->written, size));
    }
    h->written += size;
    if (mode == CANCEL_WRITE) {
        cancelled = true;
    }
    if (mode == EXPIRE_WRITE) {
        now += 121000000;
    }
    if (mode == GROW_WRITE) {
        FILE *f = fopen(path, "ab");
        assert(f);
        assert(fwrite("x", 1, 1, f) == 1);
        fclose(f);
        mode = GOOD;
    }
    return size;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h)
{
    assert(h->written == expected_size);
    responses++;
    if (mode != MISSING_PARAM) {
        esp_http_client_event_t e = {.client = h,
                                     .user_data = h->config.user_data,
                                     .event_id = HTTP_EVENT_ON_HEADER,
                                     .header_key = "x-encrypted-param",
                                     .header_value = "download-query"
                                    };
        (void)h->config.event_handler(&e);
    }
    return mode == BODY_LIMIT ? 128 * 1024 + 1 : 32769;
}

int esp_http_client_read(esp_http_client_handle_t h, char *bytes, int n)
{
    assert(!h->closed && n == 2048);
    size_t total = mode == BODY_LIMIT ? 128 * 1024 + 1 : 32769;
    if ((size_t)n > total - h->received) {
        n = total - h->received;
    }
    memset(bytes, 0, n);
    esp_http_client_event_t e = {.client = h, .user_data = h->config.user_data, .event_id = HTTP_EVENT_ON_DATA,
                                 .data = bytes, .data_len = n
                                };
    (void)h->config.event_handler(&e);
    h->received += n;
    if (h->received == total) {
        h->complete = true;
    }
    return n;
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t h)
{
    return h->complete;
}

int esp_http_client_get_status_code(esp_http_client_handle_t h)
{
    (void)h;
    return mode == BAD_STATUS ? 500 : 200;
}

static int fds(void)
{
    int n = 0;
    DIR *dir = opendir("/proc/self/fd");
    assert(dir);
    while (readdir(dir)) {
        n++;
    }
    closedir(dir);
    return n;
}

static void file_create(size_t size)
{
    plain_size = size;
    free(plain);
    free(expected);
    plain = __real_malloc(size + 1);
    expected = __real_malloc(size + 32);
    assert(plain && expected);
    for (size_t i = 0; i < size; i++) {
        plain[i] = i % 251;
    }
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite(plain, 1, size, f) == size);
    assert(!fclose(f));
}

static void reference(void)
{
    unsigned char key[16];
    for (size_t i = 0; i < 16; i++) {
        key[i] = i + 1;
    }
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    assert(c);
    assert(EVP_EncryptInit_ex(c, EVP_aes_128_ecb(), NULL, key, NULL) == 1);
    int first, last;
    assert(EVP_EncryptUpdate(c, expected, &first, plain, plain_size) == 1);
    assert(EVP_EncryptFinal_ex(c, expected + first, &last) == 1);
    expected_size = first + last;
    EVP_CIPHER_CTX_free(c);
}

static void check_info(const claw_im_wechat_upload_info_t *info)
{
    assert(info && info->plaintext_bytes == plain_size && info->ciphertext_bytes == expected_size);
    unsigned char digest[16], key[16];
    unsigned length = 0;
    assert(EVP_Digest(plain, plain_size, digest, &length, EVP_md5(), NULL) == 1 && length == 16);
    char hex[33];
    for (size_t i = 0; i < 16; i++) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    assert(!strcmp(info->md5_hex, hex));
    assert(claw_im_wechat_key_decode(info->aes_key_base64, key) == ESP_OK);
    for (size_t i = 0; i < 16; i++) {
        assert(key[i] == i + 1);
    }
    assert(!strcmp(info->aes_key_hex, info->filekey_hex));
}

static esp_err_t exchange(void)
{
    int before = fds();
    char *param = NULL;
    claw_im_wechat_upload_handle_t h = NULL;
    esp_err_t err =
    claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = path, .control = &control
    }, &h);
    if (err == ESP_OK) {
        check_info(claw_im_wechat_upload_get_info(h));
        err = claw_im_wechat_upload_send(h, "https://cdn.test/upload", &param);
        if (err == ESP_OK) {
            assert(param && !strcmp(param, "download-query"));
        } else {
            assert(!param);
        }
        free(param);
        param = NULL;
        assert(claw_im_wechat_upload_send(h, "https://cdn.test/upload", &param) == ESP_ERR_INVALID_STATE && !param);
    }
    claw_im_wechat_upload_delete(h);
    assert(!active && before == fds());
    return err;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    snprintf(path, sizeof(path), "%s/image.bin", argv[1]);
    const size_t sizes[] = {0, 1, 15, 16, 17, 1024, 2048, 200003};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
        file_create(sizes[i]);
        reference();
        largest = 0;
        assert(exchange() == ESP_OK && largest < 8192);
    }
    read_chunk = 13;
    assert(exchange() == ESP_OK);
    read_chunk = 0;
    for (mode = BAD_STATUS; mode <= GROW_WRITE; mode++) {
        int target = mode;
        esp_err_t err = exchange();
        assert(err != ESP_OK);
        mode = target;
        cancelled = false;
        now = 1000000;
    }
    mode = GOOD;
    file_create(200003);
    reference();
    for (int point = 0; point < 20; point++) {
        budget = point;
        allocation_failed = false;
        esp_err_t err = exchange();
        budget = -1;
        if (allocation_failed) {
            assert(err == ESP_ERR_NO_MEM);
        } else {
            assert(err == ESP_OK);
            break;
        }
    }
    read_calls = 0;
    read_failure = 1;
    assert(exchange() == ESP_FAIL);
    read_failure = 0;
    claw_im_wechat_upload_handle_t h = NULL;
    char *param = NULL;
    assert(claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = path, .max_file_bytes = 100
    }, &h) ==
    ESP_ERR_INVALID_SIZE &&
    !h);
    // Same-size mutation after negotiation is detected during the second scan; no final response is accepted.
    assert(claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = path
    }, &h) == ESP_OK);
    FILE *f = fopen(path, "r+b");
    assert(f);
    assert(fwrite("changed", 1, 7, f) == 7);
    fclose(f);
    changed = true;
    int before = responses;
    assert(claw_im_wechat_upload_send(h, "https://cdn.test/upload", &param) == ESP_ERR_INVALID_STATE && !param &&
           responses == before);
    claw_im_wechat_upload_delete(h);
    changed = false;
    file_create(200003);
    reference();
    assert(claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = path
    }, &h) == ESP_OK);
    assert(!truncate(path, 17));
    before = calls;
    assert(claw_im_wechat_upload_send(h, "https://cdn.test/upload", &param) == ESP_ERR_INVALID_SIZE &&
           calls == before && !param);
    claw_im_wechat_upload_delete(h);
    assert(claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = argv[1]
    }, &h) ==
    ESP_ERR_INVALID_ARG &&
    !h);
    char fifo[256];
    snprintf(fifo, sizeof(fifo), "%s/fifo", argv[1]);
    assert(!mkfifo(fifo, 0600));
    assert(claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = fifo
    }, &h) == ESP_ERR_INVALID_ARG &&
    !h);
    unlink(fifo);
    int fd = open(path, O_WRONLY);
    assert(fd >= 0 && !ftruncate(fd, 16 * 1024 * 1024 + 1));
    close(fd);
    assert(claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = path
    }, &h) == ESP_ERR_INVALID_SIZE &&
    !h);
    free(plain);
    free(expected);
    unlink(path);
    assert(!active);
    puts("WeChat bounded upload tests passed");
    return 0;
}
