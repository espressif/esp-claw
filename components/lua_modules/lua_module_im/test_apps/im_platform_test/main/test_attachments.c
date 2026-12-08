/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Real destination replacement and failed-transfer preservation; no filesystem success stubs. */
#include "cJSON.h"
#include "claw_im_attachment.h"
#include "claw_test_runner.h"
#include "im_platform_mock.h"
#include "unity.h"

#include <dirent.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

static atomic_llong s_now = 1000;
static atomic_uint s_random_id = 1;
static atomic_uint s_active;
static atomic_uint s_requests;
static atomic_bool s_cancelled;
static atomic_bool s_collide;

enum {
    GOOD,
    BAD_STATUS,
    REDIRECT,
    EMPTY,
    INCOMPLETE,
    SDK_FAIL,
    INIT_FAIL,
    CANCEL,
    DEADLINE,
    OWN_DEADLINE,
    HEADER_LIMIT,
    BAD_MIME,
    DUPLICATE_MIME,
    AUTH_FAIL
};

static int s_scenario;
static const unsigned char s_body[] = {'a', 0, 'b', 'c', 'd', 'e'};

typedef struct {
    esp_http_client_config_t config;
    bool closed;
} mock_http_t;

static int64_t mock_time(void)
{
    return atomic_load(&s_now);
}

static uint32_t mock_random(void)
{
    return atomic_load(&s_collide) ? 1 : atomic_fetch_add(&s_random_id, 1);
}

static bool stop_requested(void *ctx)
{
    (void)ctx;
    return atomic_load(&s_cancelled);
}

static esp_http_client_handle_t mock_http_init(const esp_http_client_config_t *config)
{
    TEST_ASSERT_TRUE(config->disable_auto_redirect && config->crt_bundle_attach);
    TEST_ASSERT_TRUE(config->timeout_ms > 0 && config->timeout_ms <= 2000);
    if (s_scenario == INIT_FAIL) {
        return NULL;
    }
    mock_http_t *client = im_mock_real_malloc(sizeof(*client));
    TEST_ASSERT_NOT_NULL(client);
    memset(client, 0, sizeof(*client));
    client->config = *config;
    atomic_fetch_add(&s_active, 1);
    return (esp_http_client_handle_t)client;
}

static esp_err_t mock_http_cleanup(esp_http_client_handle_t handle)
{
    mock_http_t *client = (mock_http_t *)handle;
    TEST_ASSERT_NOT_NULL(client);
    atomic_fetch_sub(&s_active, 1);
    im_mock_real_free(client);
    return ESP_OK;
}

static esp_err_t mock_http_close(esp_http_client_handle_t handle)
{
    mock_http_t *c = (mock_http_t *)handle;
    TEST_ASSERT_FALSE(c->closed);
    /* The SDK delivers DISCONNECTED synchronously before marking itself closed. */
    esp_http_client_event_t event = {
        .client = handle,
        .user_data = c->config.user_data,
        .event_id = HTTP_EVENT_DISCONNECTED,
    };
    TEST_ASSERT_EQUAL(ESP_OK, c->config.event_handler(&event));
    c->closed = true;
    return ESP_OK;
}

static esp_err_t mock_http_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    (void)c;
    TEST_ASSERT_EQUAL_STRING("Authorization", key);
    TEST_ASSERT_EQUAL_STRING("Bearer secret", value);
    return s_scenario == AUTH_FAIL ? ESP_FAIL : ESP_OK;
}

static esp_err_t mock_http_perform(esp_http_client_handle_t handle)
{
    mock_http_t *c = (mock_http_t *)handle;
    atomic_fetch_add(&s_requests, 1);
    esp_http_client_event_t event = {
        .client = handle,
        .user_data = c->config.user_data,
        .event_id = HTTP_EVENT_ON_HEADER,
        .header_key = "Content-Type",
        .header_value = "application/octet-stream",
    };
    if (s_scenario == BAD_MIME) {
        event.header_value = "text/bad\r\nvalue";
    }
    (void)c->config.event_handler(&event);
    if (s_scenario == BAD_MIME) {
        TEST_ASSERT_TRUE(c->closed);
        return ESP_OK;
    }
    if (s_scenario == HEADER_LIMIT) {
        char *large = malloc(9001);
        TEST_ASSERT_NOT_NULL(large);
        memset(large, 'h', 9000);
        large[9000] = 0;
        event.header_value = large;
        (void)c->config.event_handler(&event);
        free(large);
        TEST_ASSERT_TRUE(c->closed);
        return ESP_OK;
    }
    if (s_scenario == DUPLICATE_MIME) {
        event.header_value = "image/png";
        (void)c->config.event_handler(&event);
        TEST_ASSERT_TRUE(c->closed);
        return ESP_OK;
    }
    if (s_scenario == EMPTY) {
        return ESP_OK;
    }
    event.event_id = HTTP_EVENT_ON_DATA;
    event.data = (void *)s_body;
    event.data_len = 3;
    (void)c->config.event_handler(&event);
    if (s_scenario == SDK_FAIL) {
        return ESP_FAIL;
    }
    if (s_scenario == CANCEL) {
        atomic_store(&s_cancelled, true);
    }
    if (s_scenario == DEADLINE) {
        atomic_store(&s_now, 10000);
    }
    if (s_scenario == OWN_DEADLINE) {
        atomic_store(&s_now, 31000000);
    }
    event.data = (void *)(s_body + 3);
    esp_err_t err = c->config.event_handler(&event);
    /* Model an unending body: callback return values cannot stop its next read. */
    if (err != ESP_OK) {
        TEST_ASSERT_TRUE(c->closed);
    }
    return ESP_OK; /* Intentionally ignores callback errors to test sticky failures. */
}

static int mock_http_get_status_code(esp_http_client_handle_t c)
{
    (void)c;
    if (s_scenario == BAD_STATUS) {
        return 500;
    }
    if (s_scenario == REDIRECT) {
        return 302;
    }
    return 200;
}

static bool mock_http_is_complete(esp_http_client_handle_t c)
{
    (void)c;
    return s_scenario != INCOMPLETE;
}

static const im_http_mock_ops_t s_http_ops = {
    .init = mock_http_init,
    .cleanup = mock_http_cleanup,
    .close = mock_http_close,
    .set_header = mock_http_set_header,
    .perform = mock_http_perform,
    .get_status_code = mock_http_get_status_code,
    .is_complete = mock_http_is_complete,
};

static esp_err_t run_download(const char *url, const char *path, size_t limit,
                              const claw_im_gateway_control_t *control, size_t *bytes)
{
    claw_im_attachment_download_result_t result;
    esp_err_t err = claw_im_attachment_download(&(claw_im_attachment_download_config_t) {
        .url = url,
        .path = path,
        .max_bytes = limit,
        .control = control,
    }, &result);
    *bytes = result.size_bytes;
    return err;
}

static void expect_contents(const char *path, const void *expected, size_t size)
{
    FILE *file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    void *bytes = malloc(size + 1);
    TEST_ASSERT_NOT_NULL(bytes);
    TEST_ASSERT_EQUAL(size, fread(bytes, 1, size + 1, file));
    TEST_ASSERT_EQUAL_MEMORY(expected, bytes, size);
    TEST_ASSERT_EQUAL(0, fclose(file));
    free(bytes);
}

static void expect_no_parts(const char *directory)
{
    DIR *dir = opendir(directory);
    TEST_ASSERT_NOT_NULL(dir);
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        TEST_ASSERT_NULL(strstr(entry->d_name, ".part"));
    }
    closedir(dir);
}

static void test_paths(const char *root, char *directory, char *name, char *path)
{
    char extension[CLAW_IM_ATTACHMENT_EXT_BYTES];
    char url[64];
    char other_dir[256];
    char other_name[96];
    char other_path[256];

    claw_im_attachment_guess_extension("https://cdn/x.jpg?leak=/wrong/path", NULL, NULL, extension);
    TEST_ASSERT_EQUAL_STRING(".jpg", extension);
    claw_im_attachment_guess_extension(NULL, "bad.abcdefgh", "audio/silk", extension);
    TEST_ASSERT_EQUAL_STRING(".silk", extension);
    claw_im_attachment_guess_extension(NULL, "bad.../../file", NULL, extension);
    TEST_ASSERT_EQUAL_STRING(".bin", extension);

    TEST_ASSERT_FALSE(claw_im_attachment_normalize_url("//cdn/too-long-for-output", url, 8));
    TEST_ASSERT_TRUE(claw_im_attachment_normalize_url("//cdn/image", url, sizeof(url)));
    TEST_ASSERT_EQUAL_STRING("https://cdn/image", url);
    TEST_ASSERT_FALSE(claw_im_attachment_normalize_url("https://user:pass@cdn/image", url, sizeof(url)));

    TEST_ASSERT_EQUAL(ESP_OK, claw_im_attachment_build_saved_paths(
                          root, "test", "../a", "message", "image", ".png",
                          directory, 256, name, 96, path, 256));
    TEST_ASSERT_NULL(strstr(directory, ".."));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_attachment_build_saved_paths(
                          root, "test", ".._a", "message", "image", ".png",
                          other_dir, sizeof(other_dir), other_name, sizeof(other_name),
                          other_path, sizeof(other_path)));
    TEST_ASSERT_TRUE(strcmp(directory, other_dir) != 0);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_attachment_build_saved_paths(
                          root, "../escape", "chat", "message", "image", ".png",
                          other_dir, sizeof(other_dir), other_name, sizeof(other_name),
                          other_path, sizeof(other_path)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_attachment_build_saved_paths(
                          root, "test", "chat", "message", "image", ".jpg/..",
                          other_dir, sizeof(other_dir), other_name, sizeof(other_name),
                          other_path, sizeof(other_path)));
}

typedef struct {
    const char *path;
    unsigned char *bytes;
} writer_t;

static void write_file_task(void *arg)
{
    writer_t *writer = arg;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_attachment_save_buffer_to_file(writer->path, writer->bytes, 8192, NULL));
}

static int s_allocations_before_fail;
static size_t s_live_allocations;

static void *cjson_allocate(size_t size)
{
    if (!s_allocations_before_fail--) {
        return NULL;
    }
    void *ptr = malloc(size);
    if (ptr) {
        ++s_live_allocations;
    }
    return ptr;
}

static void cjson_release(void *ptr)
{
    if (ptr) {
        TEST_ASSERT_TRUE(s_live_allocations > 0);
        --s_live_allocations;
        free(ptr);
    }
}

static void test_metadata(const char *directory, const char *name, const char *path)
{
    claw_im_attachment_payload_config_t config = {
        .platform = "test",
        .attachment_kind = "image",
        .saved_path = path,
        .saved_dir = directory,
        .saved_name = name,
        .size_bytes = 6,
        .saved_at_ms = INT64_C(9007199254740993),
        .source_key = "platform_file_id",
        .source_value = "remote-id",
    };
    char *json = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_attachment_build_payload_json(&config, &json));
    TEST_ASSERT_NOT_NULL(json);
    cJSON *root = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL(root);
    free(json);
    json = NULL;
    TEST_ASSERT_EQUAL_STRING("9007199254740993", cJSON_GetStringValue(cJSON_GetObjectItem(root, "saved_at_ms")));
    cJSON_Delete(root);

    config.source_key = "saved_path";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_attachment_build_payload_json(&config, &json));
    TEST_ASSERT_NULL(json);
    config.source_key = "platform_file_id";

    char *caption = malloc(20001);
    TEST_ASSERT_NOT_NULL(caption);
    memset(caption, 1, 20000);
    caption[20000] = 0;
    config.caption = caption;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_attachment_build_payload_json(&config, &json));
    TEST_ASSERT_NULL(json);
    memset(caption, '\n', 20000);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_attachment_build_payload_json(&config, &json));
    TEST_ASSERT_TRUE(strlen(json) < 65536);
    free(json);
    json = NULL;
    config.caption = NULL;
    free(caption);

    bool success = false;
    for (int limit = 0; limit < 100; ++limit) {
        s_allocations_before_fail = limit;
        s_live_allocations = 0;
        cJSON_Hooks hooks = {.malloc_fn = cjson_allocate, .free_fn = cjson_release};
        cJSON_InitHooks(&hooks);
        esp_err_t err = claw_im_attachment_build_payload_json(&config, &json);
        TEST_ASSERT_TRUE(err == ESP_OK || err == ESP_ERR_NO_MEM);
        if (json) {
            success = true;
            cjson_release(json);
            json = NULL;
        }
        cJSON_InitHooks(NULL);
        TEST_ASSERT_EQUAL(0, s_live_allocations);
        if (success) {
            break;
        }
    }
    TEST_ASSERT_TRUE(success);
}

TEST_CASE("attachments atomic download, sticky errors, cancellation and metadata OOM", "[im_platform][attachments]")
{
    const char *data_root = claw_test_runner_root();
    atomic_store(&s_now, 1000);
    atomic_store(&s_random_id, 1);
    atomic_store(&s_active, 0);
    atomic_store(&s_requests, 0);
    atomic_store(&s_cancelled, false);
    atomic_store(&s_collide, false);
    s_scenario = GOOD;

    im_mock_set_paths_root(data_root);
    im_mock_set_time_fn(mock_time);
    im_mock_set_random_fn(mock_random);
    im_mock_set_http_ops(&s_http_ops);

    char root[256];
    char directory[256];
    char name[96];
    char path[256];
    char collision[300];
    snprintf(root, sizeof(root), "%s/inbox", data_root);
    test_paths(root, directory, name, path);

    const unsigned char original[] = "previous destination";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_attachment_save_buffer_to_file(path, original, sizeof(original), NULL));

    size_t bytes = 0;
    const claw_im_gateway_control_t control = {.stop_requested = stop_requested, .deadline_us = 9000};
    const int cases[] = {
        BAD_STATUS, REDIRECT, EMPTY, INCOMPLETE, SDK_FAIL, INIT_FAIL, CANCEL,
        DEADLINE, OWN_DEADLINE, HEADER_LIMIT, BAD_MIME, DUPLICATE_MIME
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        s_scenario = cases[i];
        atomic_store(&s_cancelled, false);
        atomic_store(&s_now, 1000);
        bytes = 999;
        esp_err_t err = run_download("https://cdn/file?token=secret", path, 32,
                                     s_scenario == OWN_DEADLINE ? NULL : &control, &bytes);
        TEST_ASSERT_NOT_EQUAL(ESP_OK, err);
        TEST_ASSERT_EQUAL(0, bytes);
        TEST_ASSERT_EQUAL(0, atomic_load(&s_active));
        if (s_scenario == CANCEL) {
            TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, err);
        }
        if (s_scenario == DEADLINE || s_scenario == OWN_DEADLINE) {
            TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, err);
        }
        if (s_scenario == HEADER_LIMIT) {
            TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, err);
        }
        expect_contents(path, original, sizeof(original));
        expect_no_parts(directory);
    }

    atomic_store(&s_now, 1000);
    atomic_store(&s_cancelled, false);
    s_scenario = GOOD;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, run_download("https://cdn/file", path, 4, NULL, &bytes));
    expect_contents(path, original, sizeof(original));
    expect_no_parts(directory);
    TEST_ASSERT_EQUAL(ESP_OK, run_download("https://cdn/file", path, sizeof(s_body), NULL, &bytes));
    TEST_ASSERT_EQUAL(sizeof(s_body), bytes);
    expect_contents(path, s_body, sizeof(s_body));
    expect_no_parts(directory);

    claw_im_attachment_download_config_t authenticated = {
        .url = "https://cdn/file",
        .path = path,
        .max_bytes = 32,
        .authorization = "Bearer secret",
    };
    claw_im_attachment_download_result_t result;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_attachment_download(&authenticated, &result));
    TEST_ASSERT_EQUAL(sizeof(s_body), result.size_bytes);
    TEST_ASSERT_EQUAL_STRING("application/octet-stream", result.mime);

    unsigned before = atomic_load(&s_requests);
    authenticated.authorization = "Bearer invalid\r\nheader";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_attachment_download(&authenticated, &result));
    authenticated.authorization = "Bearer secret";
    authenticated.url = "http://cdn/file";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_attachment_download(&authenticated, &result));
    authenticated.url = "https://cdn/file";
    s_scenario = AUTH_FAIL;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_attachment_download(&authenticated, &result));
    TEST_ASSERT_EQUAL(before, atomic_load(&s_requests));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_active));
    expect_contents(path, s_body, sizeof(s_body));
    expect_no_parts(directory);

    s_scenario = GOOD;
    atomic_store(&s_cancelled, true);
    unsigned calls = atomic_load(&s_requests);
    TEST_ASSERT_EQUAL(CLAW_IM_ERR_CANCELLED, run_download("https://cdn/file", path, 32, &control, &bytes));
    TEST_ASSERT_EQUAL(calls, atomic_load(&s_requests));
    expect_contents(path, s_body, sizeof(s_body));
    expect_no_parts(directory);
    atomic_store(&s_cancelled, false);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE,
                      claw_im_attachment_save_buffer_to_file(path, s_body, CLAW_IM_ATTACHMENT_MAX_BYTES + 1, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      claw_im_attachment_save_buffer_to_file("/outside/data/file", s_body, sizeof(s_body), NULL));

    snprintf(collision, sizeof(collision), "%s/.im-00000001.part", directory);
    FILE *file = fopen(collision, "wb");
    TEST_ASSERT_NOT_NULL(file);
    fputs("keep", file);
    fclose(file);
    atomic_store(&s_collide, true);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_attachment_save_buffer_to_file(path, s_body, sizeof(s_body), NULL));
    expect_contents(collision, "keep", 4);
    unlink(collision);
    atomic_store(&s_collide, false);

    /* A real file-size limit injects a buffered write/flush failure, preserving the old file. */
    struct rlimit old_limit;
    struct rlimit small_limit;
    TEST_ASSERT_EQUAL(0, getrlimit(RLIMIT_FSIZE, &old_limit));
    small_limit = old_limit;
    small_limit.rlim_cur = 1;
    signal(SIGXFSZ, SIG_IGN);
    TEST_ASSERT_EQUAL(0, setrlimit(RLIMIT_FSIZE, &small_limit));
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_attachment_save_buffer_to_file(path, original, sizeof(original), NULL));
    TEST_ASSERT_EQUAL(0, setrlimit(RLIMIT_FSIZE, &old_limit));
    expect_contents(path, s_body, sizeof(s_body));
    expect_no_parts(directory);

    writer_t a = {.path = path, .bytes = malloc(8192)};
    writer_t b = {.path = path, .bytes = malloc(8192)};
    TEST_ASSERT_NOT_NULL(a.bytes);
    TEST_ASSERT_NOT_NULL(b.bytes);
    memset(a.bytes, 'a', 8192);
    memset(b.bytes, 'b', 8192);
    im_mock_task_t one;
    im_mock_task_t two;
    im_mock_task_start(&one, write_file_task, &a);
    im_mock_task_start(&two, write_file_task, &b);
    im_mock_task_join(&one);
    im_mock_task_join(&two);

    file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    int first = fgetc(file);
    fclose(file);
    TEST_ASSERT_TRUE(first == 'a' || first == 'b');
    expect_contents(path, first == 'a' ? a.bytes : b.bytes, 8192);
    free(a.bytes);
    free(b.bytes);
    expect_no_parts(directory);
    test_metadata(directory, name, path);
}
