/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_runner.h"
#include "im_platform_mock.h"
#include "unity.h"
#include "wechat_cipher.h"
#include "wechat_upload.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int s_active;
static int s_calls;
static int s_responses;
static int s_mode;
static int s_read_calls;
static int s_read_failure;
static bool s_cancelled;
static bool s_changed;
static size_t s_read_chunk;
static int64_t s_now = 1000000;
static char s_path[256];
static unsigned char *s_plain;
static unsigned char *s_expected;
static size_t s_plain_size;
static size_t s_expected_size;

static ssize_t mock_read_hook(int fd, void *out, size_t n)
{
    if (s_read_failure && ++s_read_calls == s_read_failure) {
        return -1;
    }
    if (s_read_chunk && n > s_read_chunk) {
        n = s_read_chunk;
    }
    return im_mock_real_read(fd, out, n);
}

static int64_t mock_time(void)
{
    return s_now;
}

static const char *mock_err_name(esp_err_t e)
{
    (void)e;
    return "host-error";
}

static void mock_fill_random(void *bytes, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        ((unsigned char *)bytes)[i] = (unsigned char)(i + 1);
    }
}

static bool stop_requested(void *ctx)
{
    (void)ctx;
    return s_cancelled;
}

static const claw_im_gateway_control_t s_control = {.stop_requested = stop_requested};

enum { GOOD, BAD_STATUS, MISSING_PARAM, WRITE_FAIL, CANCEL_WRITE, EXPIRE_WRITE, BODY_LIMIT, GROW_WRITE };

typedef struct {
    esp_http_client_config_t config;
    size_t written;
    size_t received;
    bool complete;
    bool closed;
} wechat_upload_http_t;

static esp_http_client_handle_t mock_http_init(const esp_http_client_config_t *c)
{
    TEST_ASSERT_TRUE(c->disable_auto_redirect && c->crt_bundle_attach &&
                     c->timeout_ms > 0 && c->timeout_ms <= 2000);
    TEST_ASSERT_EQUAL_STRING("https://cdn.test/upload", c->url);
    wechat_upload_http_t *h = im_mock_real_malloc(sizeof(*h));
    TEST_ASSERT_NOT_NULL(h);
    memset(h, 0, sizeof(*h));
    h->config = *c;
    s_active++;
    return (esp_http_client_handle_t)h;
}

static esp_err_t mock_http_cleanup(esp_http_client_handle_t h)
{
    s_active--;
    im_mock_real_free(h);
    return ESP_OK;
}

static esp_err_t mock_http_close(esp_http_client_handle_t handle)
{
    wechat_upload_http_t *h = (wechat_upload_http_t *)handle;
    h->closed = true;
    return ESP_OK;
}

static esp_err_t mock_http_set_timeout_ms(esp_http_client_handle_t h, int ms)
{
    (void)h;
    TEST_ASSERT_TRUE(ms > 0 && ms <= 2000);
    return ESP_OK;
}

static esp_err_t mock_http_set_header(esp_http_client_handle_t h, const char *key, const char *value)
{
    (void)h;
    TEST_ASSERT_EQUAL_STRING("Content-Type", key);
    TEST_ASSERT_EQUAL_STRING("application/octet-stream", value);
    return ESP_OK;
}

static esp_err_t mock_http_open(esp_http_client_handle_t h, int size)
{
    (void)h;
    TEST_ASSERT_EQUAL(s_expected_size, (size_t)size);
    s_calls++;
    return ESP_OK;
}

static int mock_http_write(esp_http_client_handle_t handle, const char *bytes, int size)
{
    wechat_upload_http_t *h = (wechat_upload_http_t *)handle;
    TEST_ASSERT_TRUE(!h->closed && size > 0 && size <= 1024);
    if (s_mode == WRITE_FAIL) {
        return -1;
    }
    if (size > 37) {
        size = 37;
    }
    TEST_ASSERT_TRUE((size_t)size <= s_expected_size - h->written);
    if (!s_changed) {
        TEST_ASSERT_EQUAL_MEMORY(s_expected + h->written, bytes, (size_t)size);
    }
    h->written += (size_t)size;
    if (s_mode == CANCEL_WRITE) {
        s_cancelled = true;
    }
    if (s_mode == EXPIRE_WRITE) {
        s_now += 121000000;
    }
    if (s_mode == GROW_WRITE) {
        FILE *f = fopen(s_path, "ab");
        TEST_ASSERT_NOT_NULL(f);
        TEST_ASSERT_EQUAL(1, fwrite("x", 1, 1, f));
        fclose(f);
        s_mode = GOOD;
    }
    return size;
}

static int64_t mock_http_fetch_headers(esp_http_client_handle_t handle)
{
    wechat_upload_http_t *h = (wechat_upload_http_t *)handle;
    TEST_ASSERT_EQUAL(s_expected_size, h->written);
    s_responses++;
    if (s_mode != MISSING_PARAM) {
        esp_http_client_event_t e = {
            .client = handle,
            .user_data = h->config.user_data,
            .event_id = HTTP_EVENT_ON_HEADER,
            .header_key = "x-encrypted-param",
            .header_value = "download-query",
        };
        (void)h->config.event_handler(&e);
    }
    return s_mode == BODY_LIMIT ? 128 * 1024 + 1 : 32769;
}

static int mock_http_read(esp_http_client_handle_t handle, char *bytes, int n)
{
    wechat_upload_http_t *h = (wechat_upload_http_t *)handle;
    TEST_ASSERT_TRUE(!h->closed && n == 2048);
    size_t total = s_mode == BODY_LIMIT ? 128 * 1024 + 1 : 32769;
    if ((size_t)n > total - h->received) {
        n = (int)(total - h->received);
    }
    memset(bytes, 0, (size_t)n);
    esp_http_client_event_t e = {
        .client = handle,
        .user_data = h->config.user_data,
        .event_id = HTTP_EVENT_ON_DATA,
        .data = bytes,
        .data_len = n,
    };
    (void)h->config.event_handler(&e);
    h->received += (size_t)n;
    if (h->received == total) {
        h->complete = true;
    }
    return n;
}

static bool mock_http_is_complete(esp_http_client_handle_t handle)
{
    wechat_upload_http_t *h = (wechat_upload_http_t *)handle;
    return h->complete;
}

static int mock_http_get_status_code(esp_http_client_handle_t h)
{
    (void)h;
    return s_mode == BAD_STATUS ? 500 : 200;
}

static const im_http_mock_ops_t s_http_ops = {
    .init = mock_http_init,
    .cleanup = mock_http_cleanup,
    .close = mock_http_close,
    .set_timeout_ms = mock_http_set_timeout_ms,
    .set_header = mock_http_set_header,
    .open = mock_http_open,
    .write = mock_http_write,
    .fetch_headers = mock_http_fetch_headers,
    .read = mock_http_read,
    .is_complete = mock_http_is_complete,
    .get_status_code = mock_http_get_status_code,
};

static int count_open_fds(void)
{
    int n = 0;
    DIR *dir = opendir("/proc/self/fd");
    TEST_ASSERT_NOT_NULL(dir);
    while (readdir(dir) != NULL) {
        n++;
    }
    closedir(dir);
    return n;
}

static void create_test_file(size_t size)
{
    s_plain_size = size;
    im_mock_real_free(s_plain);
    im_mock_real_free(s_expected);
    s_plain = im_mock_real_malloc(size + 1);
    s_expected = im_mock_real_malloc(size + 32);
    TEST_ASSERT_TRUE(s_plain && s_expected);
    for (size_t i = 0; i < size; i++) {
        s_plain[i] = (unsigned char)(i % 251);
    }
    FILE *f = fopen(s_path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(size, fwrite(s_plain, 1, size, f));
    TEST_ASSERT_EQUAL(0, fclose(f));
}

static void build_reference(void)
{
    unsigned char key[16];
    for (size_t i = 0; i < 16; i++) {
        key[i] = (unsigned char)(i + 1);
    }
    im_mock_aes128_ecb_pkcs7_encrypt(key, s_plain, s_plain_size, s_expected, &s_expected_size);
}

static void check_upload_info(const claw_im_wechat_upload_info_t *info)
{
    TEST_ASSERT_NOT_NULL(info);
    TEST_ASSERT_EQUAL(s_plain_size, info->plaintext_bytes);
    TEST_ASSERT_EQUAL(s_expected_size, info->ciphertext_bytes);
    unsigned char digest[16];
    unsigned char key[16];
    im_mock_md5(s_plain, s_plain_size, digest);
    char hex[33];
    for (size_t i = 0; i < 16; i++) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    TEST_ASSERT_EQUAL_STRING(hex, info->md5_hex);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_key_decode(info->aes_key_base64, key));
    for (size_t i = 0; i < 16; i++) {
        TEST_ASSERT_EQUAL(i + 1, key[i]);
    }
    TEST_ASSERT_EQUAL_STRING(info->filekey_hex, info->aes_key_hex);
}

static esp_err_t run_exchange(void)
{
    int prev_budget = im_mock_alloc_set_budget(-1);
    int before = count_open_fds();
    im_mock_alloc_set_budget(prev_budget);

    char *param = NULL;
    claw_im_wechat_upload_handle_t h = NULL;
    esp_err_t err = claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = s_path,
        .control = &s_control,
    }, &h);
    if (err == ESP_OK) {
        check_upload_info(claw_im_wechat_upload_get_info(h));
        err = claw_im_wechat_upload_send(h, "https://cdn.test/upload", &param);
        if (err == ESP_OK) {
            TEST_ASSERT_NOT_NULL(param);
            TEST_ASSERT_EQUAL_STRING("download-query", param);
        } else {
            TEST_ASSERT_NULL(param);
        }
        free(param);
        param = NULL;
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_upload_send(h, "https://cdn.test/upload", &param));
        TEST_ASSERT_NULL(param);
    }
    claw_im_wechat_upload_delete(h);

    prev_budget = im_mock_alloc_set_budget(-1);
    TEST_ASSERT_EQUAL(0, s_active);
    TEST_ASSERT_EQUAL(before, count_open_fds());
    im_mock_alloc_set_budget(prev_budget);
    return err;
}

TEST_CASE("wechat bounded streaming upload, tamper detection and OOM", "[im_platform][wechat_upload]")
{
    const char *root_dir = claw_test_runner_root();
    s_active = 0;
    s_calls = 0;
    s_responses = 0;
    s_mode = GOOD;
    s_read_calls = 0;
    s_read_failure = 0;
    s_cancelled = false;
    s_changed = false;
    s_read_chunk = 0;
    s_now = 1000000;
    s_plain = NULL;
    s_expected = NULL;
    s_plain_size = 0;
    s_expected_size = 0;

    im_mock_set_read_hook(mock_read_hook);
    im_mock_set_time_fn(mock_time);
    im_mock_set_err_name_fn(mock_err_name);
    im_mock_set_fill_random_fn(mock_fill_random);
    im_mock_set_http_ops(&s_http_ops);

    snprintf(s_path, sizeof(s_path), "%s/image.bin", root_dir);
    const size_t sizes[] = {0, 1, 15, 16, 17, 1024, 2048, 200003};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
        create_test_file(sizes[i]);
        build_reference();
        im_mock_alloc_reset();
        im_mock_alloc_set_track_largest(true);
        TEST_ASSERT_EQUAL(ESP_OK, run_exchange());
        TEST_ASSERT_TRUE(im_mock_alloc_largest() < 8192);
    }
    im_mock_alloc_set_track_largest(false);

    s_read_chunk = 13;
    TEST_ASSERT_EQUAL(ESP_OK, run_exchange());
    s_read_chunk = 0;

    for (s_mode = BAD_STATUS; s_mode <= GROW_WRITE; s_mode++) {
        int target = s_mode;
        TEST_ASSERT_NOT_EQUAL(ESP_OK, run_exchange());
        s_mode = target;
        s_cancelled = false;
        s_now = 1000000;
    }

    s_mode = GOOD;
    create_test_file(200003);
    build_reference();
    bool completed = false;
    for (int point = 0; point < 20; point++) {
        im_mock_alloc_start_budget(point);
        esp_err_t err = run_exchange();
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, err);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            completed = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(completed);

    s_read_calls = 0;
    s_read_failure = 1;
    TEST_ASSERT_EQUAL(ESP_FAIL, run_exchange());
    s_read_failure = 0;

    claw_im_wechat_upload_handle_t h = NULL;
    char *param = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = s_path,
        .max_file_bytes = 100,
    }, &h));
    TEST_ASSERT_NULL(h);

    /* Same-size mutation after negotiation is detected during the second scan; no final response is accepted. */
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = s_path,
    }, &h));
    FILE *f = fopen(s_path, "r+b");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(7, fwrite("changed", 1, 7, f));
    fclose(f);
    s_changed = true;
    int before = s_responses;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_wechat_upload_send(h, "https://cdn.test/upload", &param));
    TEST_ASSERT_NULL(param);
    TEST_ASSERT_EQUAL(before, s_responses);
    claw_im_wechat_upload_delete(h);
    s_changed = false;

    create_test_file(200003);
    build_reference();
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = s_path,
    }, &h));
    TEST_ASSERT_EQUAL(0, truncate(s_path, 17));
    before = s_calls;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_wechat_upload_send(h, "https://cdn.test/upload", &param));
    TEST_ASSERT_EQUAL(before, s_calls);
    TEST_ASSERT_NULL(param);
    claw_im_wechat_upload_delete(h);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = root_dir,
    }, &h));
    TEST_ASSERT_NULL(h);

    char fifo[256];
    snprintf(fifo, sizeof(fifo), "%s/fifo", root_dir);
    TEST_ASSERT_EQUAL(0, mkfifo(fifo, 0600));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = fifo,
    }, &h));
    TEST_ASSERT_NULL(h);
    unlink(fifo);

    int fd = open(s_path, O_WRONLY);
    TEST_ASSERT_TRUE(fd >= 0);
    TEST_ASSERT_EQUAL(0, ftruncate(fd, 16 * 1024 * 1024 + 1));
    close(fd);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_wechat_upload_create(&(claw_im_wechat_upload_config_t) {
        .path = s_path,
    }, &h));
    TEST_ASSERT_NULL(h);

    im_mock_real_free(s_plain);
    im_mock_real_free(s_expected);
    s_plain = NULL;
    s_expected = NULL;
    unlink(s_path);
    TEST_ASSERT_EQUAL(0, s_active);
}
