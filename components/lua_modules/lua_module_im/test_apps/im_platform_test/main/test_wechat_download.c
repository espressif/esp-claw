/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_im_attachment.h"
#include "claw_test_runner.h"
#include "im_platform_mock.h"
#include "unity.h"
#include "wechat_download.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *s_root;
static char s_path[256];
static unsigned char *s_plain;
static unsigned char *s_wire;
static size_t s_plain_size;
static size_t s_wire_size;
static int s_active;
static int s_calls;
static int s_mode;
static bool s_cancelled;
static int64_t s_now = 1000000;
static uint32_t s_random_seq = 1;

static const unsigned char s_key[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

static int64_t mock_time(void)
{
    return s_now;
}

static uint32_t mock_random(void)
{
    return s_random_seq++;
}

static const char *mock_err_name(esp_err_t e)
{
    (void)e;
    return "host-error";
}

static bool stop_requested(void *ctx)
{
    (void)ctx;
    return s_cancelled;
}

static const claw_im_gateway_control_t s_control = {.stop_requested = stop_requested};

enum { GOOD, BAD_STATUS, EMPTY, TRUNCATED, CANCEL_BODY, EXPIRE_BODY, FALLBACK, FALLBACK_EXPIRE, INCOMPLETE };

typedef struct {
    esp_http_client_config_t config;
    size_t read;
    size_t total;
    bool closed;
    bool complete;
    bool fallback;
} wechat_dl_http_t;

static void write_old_file(void)
{
    FILE *f = fopen(s_path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(3, fwrite("old", 1, 3, f));
    TEST_ASSERT_EQUAL(0, fclose(f));
}

static void expect_unchanged(void)
{
    char bytes[4] = {0};
    FILE *f = fopen(s_path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(3, fread(bytes, 1, sizeof(bytes), f));
    TEST_ASSERT_EQUAL_MEMORY("old", bytes, 3);
    fclose(f);
}

static esp_http_client_handle_t mock_http_init(const esp_http_client_config_t *c)
{
    TEST_ASSERT_TRUE(c->method == HTTP_METHOD_GET && c->disable_auto_redirect &&
                     c->crt_bundle_attach && c->timeout_ms > 0 && c->timeout_ms <= 2000);
    wechat_dl_http_t *h = im_mock_real_malloc(sizeof(*h));
    TEST_ASSERT_NOT_NULL(h);
    memset(h, 0, sizeof(*h));
    h->config = *c;
    h->fallback = !strcmp(c->url, "https://cdn.test/fallback");
    if (h->fallback) {
        expect_unchanged();
    }
    h->total = s_mode == EMPTY ? 0 : (s_mode == TRUNCATED ? s_wire_size - 1 : s_wire_size);
    s_active++;
    return (esp_http_client_handle_t)h;
}

static esp_err_t mock_http_cleanup(esp_http_client_handle_t h)
{
    im_mock_real_free(h);
    s_active--;
    return ESP_OK;
}

static esp_err_t mock_http_close(esp_http_client_handle_t handle)
{
    wechat_dl_http_t *h = (wechat_dl_http_t *)handle;
    if (!h->closed) {
        h->closed = true;
        esp_http_client_event_t e = {
            .client = handle,
            .user_data = h->config.user_data,
            .event_id = HTTP_EVENT_DISCONNECTED,
        };
        TEST_ASSERT_EQUAL(ESP_OK, h->config.event_handler(&e));
    }
    return ESP_OK;
}

static esp_err_t mock_http_set_timeout_ms(esp_http_client_handle_t h, int ms)
{
    (void)h;
    TEST_ASSERT_TRUE(ms > 0 && ms <= 2000);
    return ESP_OK;
}

static esp_err_t mock_http_set_header(esp_http_client_handle_t h, const char *k, const char *v)
{
    (void)h;
    (void)k;
    (void)v;
    TEST_FAIL_MESSAGE("unexpected set_header");
    return ESP_FAIL;
}

static esp_err_t mock_http_open(esp_http_client_handle_t h, int size)
{
    (void)h;
    TEST_ASSERT_EQUAL(0, size);
    s_calls++;
    return ESP_OK;
}

static int mock_http_write(esp_http_client_handle_t h, const char *b, int n)
{
    (void)h;
    (void)b;
    (void)n;
    TEST_FAIL_MESSAGE("unexpected write");
    return -1;
}

static int64_t mock_http_fetch_headers(esp_http_client_handle_t handle)
{
    wechat_dl_http_t *h = (wechat_dl_http_t *)handle;
    if (s_mode == EMPTY) {
        h->complete = true;
    }
    if (s_mode == FALLBACK_EXPIRE) {
        s_now += h->fallback ? 10000000 : 25000000;
    }
    return (int64_t)h->total;
}

static int mock_http_read(esp_http_client_handle_t handle, char *out, int size)
{
    (void)out;
    wechat_dl_http_t *h = (wechat_dl_http_t *)handle;
    TEST_ASSERT_TRUE(!h->closed && size == 2048);
    if (h->read == h->total) {
        return 0;
    }
    size_t n = h->total - h->read;
    if (n > 997) {
        n = 997; /* Unaligned encrypted blocks across SDK events. */
    }
    if (s_mode == CANCEL_BODY) {
        s_cancelled = true;
    }
    if (s_mode == EXPIRE_BODY) {
        s_now += 31000000;
    }
    esp_http_client_event_t e = {
        .client = handle,
        .user_data = h->config.user_data,
        .event_id = HTTP_EVENT_ON_DATA,
        .data = s_wire + h->read,
        .data_len = (int)n,
    };
    (void)h->config.event_handler(&e); /* Errors must close the transport even when the SDK ignores this return. */
    h->read += n;
    if (h->read == h->total && s_mode != INCOMPLETE) {
        h->complete = true;
    }
    return (int)n;
}

static bool mock_http_is_complete(esp_http_client_handle_t handle)
{
    wechat_dl_http_t *h = (wechat_dl_http_t *)handle;
    return h->complete;
}

static int mock_http_get_status_code(esp_http_client_handle_t handle)
{
    wechat_dl_http_t *h = (wechat_dl_http_t *)handle;
    return s_mode == BAD_STATUS || ((s_mode == FALLBACK || s_mode == FALLBACK_EXPIRE) && !h->fallback) ? 403 : 200;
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

static void make_wire(size_t size, bool encrypted)
{
    im_mock_real_free(s_plain);
    im_mock_real_free(s_wire);
    s_plain_size = size;
    s_plain = im_mock_real_malloc(size + 1);
    s_wire = im_mock_real_malloc(size + 32);
    TEST_ASSERT_TRUE(s_plain && s_wire);
    for (size_t i = 0; i < size; i++) {
        s_plain[i] = (unsigned char)(i % 251);
    }
    if (!encrypted) {
        memcpy(s_wire, s_plain, size);
        s_wire_size = size;
        return;
    }
    im_mock_aes128_ecb_pkcs7_encrypt(s_key, s_plain, size, s_wire, &s_wire_size);
}

static void expect_no_temporaries(void)
{
    DIR *d = opendir(s_root);
    TEST_ASSERT_NOT_NULL(d);
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        TEST_ASSERT_TRUE(strncmp(entry->d_name, ".im-", 4) != 0);
    }
    closedir(d);
}

static esp_err_t run_download(bool encrypted, size_t maximum)
{
    size_t size = 123;
    int prev_budget = im_mock_alloc_set_budget(-1);
    write_old_file();
    im_mock_alloc_set_budget(prev_budget);
    esp_err_t err = claw_im_wechat_download_file(&(claw_im_wechat_download_config_t) {
        .url = "https://cdn.test/download",
        .fallback_url = "https://cdn.test/fallback",
        .path = s_path,
        .aes_key_base64 = encrypted ? "AAECAwQFBgcICQoLDA0ODw==" : NULL,
        .max_plaintext_bytes = maximum,
        .control = &s_control,
    }, &size);
    prev_budget = im_mock_alloc_set_budget(-1);
    if (err == ESP_OK) {
        TEST_ASSERT_EQUAL(s_plain_size, size);
        FILE *f = fopen(s_path, "rb");
        TEST_ASSERT_NOT_NULL(f);
        unsigned char buf[1024];
        size_t at = 0;
        while (at < size) {
            size_t n = size - at;
            if (n > sizeof(buf)) {
                n = sizeof(buf);
            }
            TEST_ASSERT_EQUAL(n, fread(buf, 1, n, f));
            TEST_ASSERT_EQUAL_MEMORY(s_plain + at, buf, n);
            at += n;
        }
        TEST_ASSERT_EQUAL(EOF, fgetc(f));
        fclose(f);
    } else {
        TEST_ASSERT_EQUAL(0, size);
        expect_unchanged();
    }
    TEST_ASSERT_EQUAL(0, s_active);
    expect_no_temporaries();
    im_mock_alloc_set_budget(prev_budget);
    return err;
}

static esp_err_t ignores_writer_error(claw_im_attachment_write_fn write_fn, void *write_ctx, void *ctx)
{
    (void)ctx;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, write_fn(NULL, 1, write_ctx));
    return ESP_OK;
}

TEST_CASE("wechat streaming download decryption, fallback and OOM", "[im_platform][wechat_download]")
{
    s_root = claw_test_runner_root();
    s_plain = NULL;
    s_wire = NULL;
    s_plain_size = 0;
    s_wire_size = 0;
    s_active = 0;
    s_calls = 0;
    s_mode = GOOD;
    s_cancelled = false;
    s_now = 1000000;
    s_random_seq = 1;

    im_mock_set_paths_root(s_root);
    im_mock_set_time_fn(mock_time);
    im_mock_set_random_fn(mock_random);
    im_mock_set_err_name_fn(mock_err_name);
    im_mock_set_http_ops(&s_http_ops);

    snprintf(s_path, sizeof(s_path), "%s/media.bin", s_root);
    const size_t sizes[] = {0, 1, 15, 16, 17, 1024, 2048, 200003};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
        make_wire(sizes[i], true);
        im_mock_alloc_reset();
        im_mock_alloc_set_track_largest(true);
        TEST_ASSERT_EQUAL(ESP_OK, run_download(true, sizes[i] ? sizes[i] : 1));
        TEST_ASSERT_TRUE(im_mock_alloc_largest() < 8192);
    }
    im_mock_alloc_set_track_largest(false);

    make_wire(200003, false);
    TEST_ASSERT_EQUAL(ESP_OK, run_download(false, 200003));
    make_wire(200003, true);
    for (s_mode = BAD_STATUS; s_mode <= INCOMPLETE; s_mode++) {
        s_calls = 0;
        esp_err_t err = run_download(true, 200003);
        if (s_mode == FALLBACK) {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            TEST_ASSERT_EQUAL(2, s_calls);
        } else {
            TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
        }
        if (s_mode == TRUNCATED || s_mode == CANCEL_BODY || s_mode == EXPIRE_BODY) {
            TEST_ASSERT_EQUAL(1, s_calls);
        }
        s_cancelled = false;
        s_now = 1000000;
    }

    s_mode = GOOD;
    s_calls = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, run_download(true, 200002));
    TEST_ASSERT_EQUAL(1, s_calls);

    /* Force a last plaintext block with padding 0; earlier plaintext must never replace the old file. */
    unsigned char zero[16] = {0};
    im_mock_aes128_ecb_block(s_key, zero, s_wire + s_wire_size - 16);
    s_calls = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, run_download(true, 200003));
    TEST_ASSERT_EQUAL(1, s_calls);

    make_wire(200003, true);
    bool completed = false;
    for (int point = 0; point < 20; point++) {
        s_calls = 0;
        im_mock_alloc_start_budget(point);
        esp_err_t err = run_download(true, 200003);
        im_mock_alloc_set_budget(-1);
        if (im_mock_alloc_failed()) {
            TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, err);
            TEST_ASSERT_TRUE(s_calls <= 1);
        } else {
            TEST_ASSERT_EQUAL(ESP_OK, err);
            completed = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(completed);

    im_mock_set_aes_failure(2);
    s_calls = 0;
    TEST_ASSERT_EQUAL(ESP_FAIL, run_download(true, 200003));
    TEST_ASSERT_EQUAL(1, s_calls);
    im_mock_set_aes_failure(0);

    size_t bytes = 1;
    write_old_file();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_attachment_save_stream(&(claw_im_attachment_stream_config_t) {
        .path = s_path,
        .produce = ignores_writer_error,
    }, &bytes));
    TEST_ASSERT_EQUAL(0, bytes);
    expect_unchanged();
    expect_no_temporaries();

    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_wechat_download_file(&(claw_im_wechat_download_config_t) {
        .url = "https://cdn.test/download",
        .path = s_path,
        .aes_key_base64 = "broken",
    }, &bytes));
    TEST_ASSERT_EQUAL(0, bytes);
    expect_unchanged();
    expect_no_temporaries();

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_download_file(&(claw_im_wechat_download_config_t) {
        .url = "https://cdn.test/download",
        .path = "/outside.bin",
    }, &bytes));
    TEST_ASSERT_EQUAL(0, bytes);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_wechat_download_file(&(claw_im_wechat_download_config_t) {
        .url = "https://cdn.test/download",
        .path = s_path,
        .max_plaintext_bytes = 16 * 1024 * 1024 + 1,
    }, &bytes));
    TEST_ASSERT_EQUAL(0, bytes);

    im_mock_real_free(s_plain);
    im_mock_real_free(s_wire);
    s_plain = NULL;
    s_wire = NULL;
    unlink(s_path);
}
