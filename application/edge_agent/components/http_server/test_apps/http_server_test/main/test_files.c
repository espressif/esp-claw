/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../http_server_files_api.c"
#include "claw_test_runner.h"
#include "unity.h"

static http_server_ctx_t s_files_ctx;
static char s_resp_status[64];
static int s_err_code;
static char s_resp_body[256];
static uint64_t s_mock_total_bytes;
static uint64_t s_mock_free_bytes;

http_server_ctx_t *http_server_ctx(void)
{
    return &s_files_ctx;
}

esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *status)
{
    (void)req;
    strlcpy(s_resp_status, status ? status : "", sizeof(s_resp_status));
    return ESP_OK;
}

esp_err_t httpd_resp_send_err(httpd_req_t *req, httpd_err_code_t code, const char *message)
{
    (void)req;
    s_err_code = code;
    strlcpy(s_resp_body, message ? message : "", sizeof(s_resp_body));
    return ESP_OK;
}

esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *str)
{
    (void)req;
    strlcpy(s_resp_body, str ? str : "", sizeof(s_resp_body));
    return ESP_OK;
}

size_t httpd_req_get_url_query_len(httpd_req_t *req)
{
    return (req && req->query) ? strlen(req->query) : 0;
}

esp_err_t httpd_req_get_url_query_str(httpd_req_t *req, char *buf, size_t buf_len)
{
    if (!req || !req->query || !buf || buf_len == 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if (strlcpy(buf, req->query, buf_len) >= buf_len) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

esp_err_t httpd_query_key_value(const char *qry_str, const char *key, char *val, size_t val_size)
{
    if (!qry_str || !key || !val || val_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t key_len = strlen(key);
    const char *cursor = qry_str;
    while (*cursor) {
        const char *eq = strchr(cursor, '=');
        if (!eq) {
            break;
        }
        const char *amp = strchr(eq + 1, '&');
        size_t value_len = amp ? (size_t)(amp - (eq + 1)) : strlen(eq + 1);
        if ((size_t)(eq - cursor) == key_len && strncmp(cursor, key, key_len) == 0) {
            if (value_len >= val_size) {
                return ESP_ERR_INVALID_SIZE;
            }
            memcpy(val, eq + 1, value_len);
            val[value_len] = '\0';
            return ESP_OK;
        }
        if (!amp) {
            break;
        }
        cursor = amp + 1;
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t httpd_register_uri_handler(httpd_handle_t server, const httpd_uri_t *uri)
{
    (void)server;
    (void)uri;
    return ESP_OK;
}

static esp_err_t mock_space_provider(void *ctx, uint64_t *total_bytes, uint64_t *free_bytes)
{
    (void)ctx;
    *total_bytes = s_mock_total_bytes;
    *free_bytes = s_mock_free_bytes;
    return ESP_OK;
}

static void reset_files_test_state(void)
{
    memset(&s_files_ctx, 0, sizeof(s_files_ctx));
    strlcpy(s_files_ctx.storage_base_path, claw_test_runner_root(), sizeof(s_files_ctx.storage_base_path));
    s_resp_status[0] = '\0';
    s_err_code = 0;
    s_resp_body[0] = '\0';
    claw_paths_set_space_provider(CLAW_PATH_DATA, NULL, NULL);
}

static char *alloc_pattern(size_t size, unsigned seed)
{
    char *buf = malloc(size);
    TEST_ASSERT_NOT_NULL(buf);
    for (size_t i = 0; i < size; ++i) {
        buf[i] = (char)('A' + ((i + seed) % 26));
    }
    return buf;
}

static void assert_file_matches(const char *rel_path, const char *expected, size_t expected_len)
{
    char full_path[HTTP_SERVER_PATH_MAX];
    TEST_ASSERT_EQUAL(ESP_OK, http_server_resolve_storage_path(rel_path, full_path, sizeof(full_path)));
    FILE *file = fopen(full_path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    char *actual = malloc(expected_len + 1);
    TEST_ASSERT_NOT_NULL(actual);
    size_t n = fread(actual, 1, expected_len + 1, file);
    fclose(file);
    TEST_ASSERT_EQUAL_UINT((unsigned)expected_len, (unsigned)n);
    TEST_ASSERT_EQUAL_UINT8_ARRAY((const uint8_t *)expected, (const uint8_t *)actual, expected_len);
    free(actual);
}

TEST_CASE("files_upload_handler supports whole-file and chunked uploads with rollback and retry", "[http_server]")
{
    reset_files_test_state();

    // 1. Legacy single-request upload without offset.
    const size_t legacy_len = 5000;
    char *legacy_data = alloc_pattern(legacy_len, 1);
    httpd_req_t req = {
        .query = "path=%2Flegacy.bin",
        .input = legacy_data,
        .content_len = (int)legacy_len,
    };
    TEST_ASSERT_EQUAL(ESP_OK, files_upload_handler(&req));
    TEST_ASSERT_EQUAL_STRING("{\"ok\":true}", s_resp_body);
    assert_file_matches("/legacy.bin", legacy_data, legacy_len);
    free(legacy_data);

    // 2. Chunked upload across multiple offsets, including failure/rollback and idempotent retry.
    const size_t total_len = 24000;
    const size_t first_len = 10000;
    const size_t second_len = total_len - first_len;
    char *full_data = alloc_pattern(total_len, 7);

    req = (httpd_req_t) {
        .query = "path=%2Fchunked.bin&offset=0&total=24000",
        .input = full_data,
        .content_len = (int)first_len,
    };
    TEST_ASSERT_EQUAL(ESP_OK, files_upload_handler(&req));
    assert_file_matches("/chunked.bin", full_data, first_len);

    // Reject out-of-order offset without corrupting committed prefix (small body drained to avoid RST).
    req = (httpd_req_t) {
        .query = "path=%2Fchunked.bin&offset=4096",
        .input = full_data + 4096,
        .content_len = 1024,
    };
    TEST_ASSERT_EQUAL(ESP_OK, files_upload_handler(&req));
    TEST_ASSERT_EQUAL(HTTPD_400_BAD_REQUEST, s_err_code);
    TEST_ASSERT_EQUAL_UINT(1024U, (unsigned)req.cursor);
    assert_file_matches("/chunked.bin", full_data, first_len);

    // Fail after partial write (>8 KiB buffer) and verify rollback to offset=10000.
    req = (httpd_req_t) {
        .query = "path=%2Fchunked.bin&offset=10000",
        .input = full_data + first_len,
        .content_len = (int)second_len,
        .fail_at = HTTP_SERVER_UPLOAD_BUFFER_SIZE + 512,
        .fail_err = HTTPD_SOCK_ERR_TIMEOUT,
    };
    TEST_ASSERT_EQUAL(ESP_FAIL, files_upload_handler(&req));
    TEST_ASSERT_EQUAL(HTTPD_408_REQ_TIMEOUT, s_err_code);
    assert_file_matches("/chunked.bin", full_data, first_len);

    // Retry the failed chunk and verify full file content.
    req = (httpd_req_t) {
        .query = "path=%2Fchunked.bin&offset=10000",
        .input = full_data + first_len,
        .content_len = (int)second_len,
    };
    TEST_ASSERT_EQUAL(ESP_OK, files_upload_handler(&req));
    assert_file_matches("/chunked.bin", full_data, total_len);
    free(full_data);
}

TEST_CASE("files_upload_handler enforces storage space preflight including overwrite reclaim", "[http_server]")
{
    reset_files_test_state();

    s_mock_total_bytes = 65536;
    s_mock_free_bytes = 4096;
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set_space_provider(CLAW_PATH_DATA, mock_space_provider, NULL));

    // Reject first chunk when declared total exceeds free space; small body is drained cleanly.
    char buf[8192];
    memset(buf, 'x', sizeof(buf));
    httpd_req_t req = {
        .query = "path=%2Fbig.bin&offset=0&total=16384",
        .input = buf,
        .content_len = 4096,
    };
    TEST_ASSERT_EQUAL(ESP_OK, files_upload_handler(&req));
    TEST_ASSERT_EQUAL_STRING("507 Insufficient Storage", s_resp_status);
    TEST_ASSERT_EQUAL_UINT(4096U, (unsigned)req.cursor);

    char full_path[HTTP_SERVER_PATH_MAX];
    TEST_ASSERT_EQUAL(ESP_OK, http_server_resolve_storage_path("/big.bin", full_path, sizeof(full_path)));
    TEST_ASSERT_NULL(fopen(full_path, "rb"));

    // Create an existing 4096-byte file; overwriting with 6144 bytes only needs 2048 net free bytes.
    req = (httpd_req_t) {
        .query = "path=%2Freplace.bin",
        .input = buf,
        .content_len = 4096,
    };
    TEST_ASSERT_EQUAL(ESP_OK, files_upload_handler(&req));
    s_mock_free_bytes = 2048;
    req = (httpd_req_t) {
        .query = "path=%2Freplace.bin&offset=0&total=6144",
        .input = buf,
        .content_len = 4096,
    };
    TEST_ASSERT_EQUAL(ESP_OK, files_upload_handler(&req));

    // Appending chunk that exceeds free space must fail with 507 and drain <= 64 KiB body.
    s_mock_free_bytes = 1024;
    s_resp_status[0] = '\0';
    req = (httpd_req_t) {
        .query = "path=%2Freplace.bin&offset=4096",
        .input = buf,
        .content_len = 2048,
    };
    TEST_ASSERT_EQUAL(ESP_OK, files_upload_handler(&req));
    TEST_ASSERT_EQUAL_STRING("507 Insufficient Storage", s_resp_status);
    TEST_ASSERT_EQUAL_UINT(2048U, (unsigned)req.cursor);

    // Requests exceeding HTTP_SERVER_UPLOAD_DRAIN_MAX skip draining and abort via ESP_FAIL.
    s_resp_status[0] = '\0';
    req = (httpd_req_t) {
        .query = "path=%2Fhuge.bin",
        .input = buf,
        .content_len = HTTP_SERVER_UPLOAD_DRAIN_MAX + 1024,
    };
    TEST_ASSERT_EQUAL(ESP_FAIL, files_upload_handler(&req));
    TEST_ASSERT_EQUAL_STRING("507 Insufficient Storage", s_resp_status);
    TEST_ASSERT_EQUAL_UINT(0U, (unsigned)req.cursor);

    claw_paths_set_space_provider(CLAW_PATH_DATA, NULL, NULL);
}
