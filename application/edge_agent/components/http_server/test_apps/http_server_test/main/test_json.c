/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http_server_priv.h"
#include "unity.h"

static char *s_response;
static size_t s_length;
static size_t s_chunks;
static bool s_completed;
static bool s_fail_send;
static int s_recv_timeouts;

esp_err_t httpd_resp_set_type(httpd_req_t *req, const char *type)
{
    (void)req;
    (void)type;
    return ESP_OK;
}

esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *name, const char *value)
{
    (void)req;
    (void)name;
    (void)value;
    return ESP_OK;
}

esp_err_t httpd_resp_send_500(httpd_req_t *req)
{
    (void)req;
    return ESP_OK;
}

esp_err_t httpd_resp_send_chunk(httpd_req_t *req, const char *bytes, size_t size)
{
    (void)req;
    if (s_fail_send) {
        return ESP_FAIL;
    }
    if (!bytes) {
        s_completed = true;
        return ESP_OK;
    }
    TEST_ASSERT_LESS_OR_EQUAL(512U, (unsigned)size);
    ++s_chunks;
    char *next = realloc(s_response, s_length + size + 1);
    TEST_ASSERT_NOT_NULL(next);
    s_response = next;
    memcpy(s_response + s_length, bytes, size);
    s_length += size;
    s_response[s_length] = '\0';
    return ESP_OK;
}

int httpd_req_recv(httpd_req_t *req, char *out, size_t size)
{
    if (s_recv_timeouts > 0) {
        --s_recv_timeouts;
        return HTTPD_SOCK_ERR_TIMEOUT;
    }
    if (req->fail_at > 0) {
        if (req->cursor >= req->fail_at) {
            return req->fail_err ? req->fail_err : HTTPD_SOCK_ERR_FAIL;
        }
        size_t until_fail = req->fail_at - req->cursor;
        if (size > until_fail) {
            size = until_fail;
        }
    }
    size_t remaining = (size_t)req->content_len - req->cursor;
    if (size > remaining) {
        size = remaining;
    }
    memcpy(out, req->input + req->cursor, size);
    req->cursor += size;
    return (int)size;
}

TEST_CASE("http_server handles bounded streaming JSON, escaping, large strings, failed sends and strict input limits", "[http_server]")
{
    free(s_response);
    s_response = NULL;
    s_length = 0;
    s_chunks = 0;
    s_completed = false;
    s_fail_send = false;
    s_recv_timeouts = 0;

    char *text = malloc(32769);
    TEST_ASSERT_NOT_NULL(text);
    for (size_t i = 0; i < 32768; ++i) {
        text[i] = i % 32 ? 'x' : '\n';
    }
    text[32768] = '\0';

    cJSON *root = cJSON_CreateObject();
    TEST_ASSERT_NOT_NULL(root);
    cJSON_AddStringToObject(root, "text", text);
    cJSON_AddStringToObject(root, "quote\"\\", "你好\t\r\"\\");
    cJSON_AddNumberToObject(root, "number", 4294967295.0);
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON *array = cJSON_AddArrayToObject(root, "array");
    cJSON_AddItemToArray(array, cJSON_CreateNull());
    cJSON_AddItemToArray(array, cJSON_CreateNumber(-1.25e-100));

    httpd_req_t req = {0};
    TEST_ASSERT_EQUAL(ESP_OK, http_server_send_json_response(&req, root));
    TEST_ASSERT_TRUE(s_completed && s_chunks > 64);

    cJSON *parsed = cJSON_Parse(s_response);
    TEST_ASSERT_NOT_NULL(parsed);
    TEST_ASSERT_EQUAL_STRING(text, cJSON_GetStringValue(cJSON_GetObjectItem(parsed, "text")));
    TEST_ASSERT_EQUAL_STRING("你好\t\r\"\\", cJSON_GetStringValue(cJSON_GetObjectItem(parsed, "quote\"\\")));
    TEST_ASSERT_EQUAL_DOUBLE(4294967295.0, cJSON_GetNumberValue(cJSON_GetObjectItem(parsed, "number")));
    TEST_ASSERT_TRUE(cJSON_IsNull(cJSON_GetArrayItem(cJSON_GetObjectItem(parsed, "array"), 0)));
    cJSON_Delete(parsed);
    free(s_response);
    s_response = NULL;
    s_length = 0;

    s_fail_send = true;
    root = cJSON_CreateString(text);
    TEST_ASSERT_EQUAL(ESP_FAIL, http_server_send_json_response(&req, root));
    s_fail_send = false;

    static const char *const k_invalid[] = {
        "{\"x\":\"\\u0000\"}",
        "{} trailing",
        "[[[[[[[[[[[[[[[[[0]]]]]]]]]]]]]]]]]",
    };
    for (size_t i = 0; i < sizeof(k_invalid) / sizeof(k_invalid[0]); ++i) {
        req = (httpd_req_t) {
            .input = k_invalid[i], .content_len = (int)strlen(k_invalid[i])
        };
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, http_server_parse_json_body(&req, &parsed));
    }

    const char *valid = "{\"text\":\"你好\",\"ok\":true}";
    req = (httpd_req_t) {
        .input = valid, .content_len = (int)strlen(valid)
    };
    TEST_ASSERT_EQUAL(ESP_OK, http_server_parse_json_body(&req, &parsed));
    cJSON_Delete(parsed);

    char *body = NULL;
    req = (httpd_req_t) {
        .input = text, .content_len = 32768
    };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, http_server_read_body(&req, 32767, &body));
    TEST_ASSERT_NULL(body);

    req = (httpd_req_t) {
        .input = "", .content_len = 0
    };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, http_server_read_body(&req, 32768, &body));
    TEST_ASSERT_NULL(body);

    req = (httpd_req_t) {
        .input = text, .content_len = 32768
    };
    TEST_ASSERT_EQUAL(ESP_OK, http_server_read_body(&req, 32768, &body));
    TEST_ASSERT_EQUAL_UINT(32768U, (unsigned)strlen(body));
    TEST_ASSERT_EQUAL_STRING(text, body);

    free(body);
    body = NULL;

    s_recv_timeouts = 1;
    req = (httpd_req_t) {
        .input = text, .content_len = 32768
    };
    TEST_ASSERT_EQUAL(ESP_OK, http_server_read_body(&req, 32768, &body));
    TEST_ASSERT_EQUAL_STRING(text, body);
    free(body);
    body = NULL;

    s_recv_timeouts = 2;
    req = (httpd_req_t) {
        .input = text, .content_len = 32768
    };
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, http_server_read_body(&req, 32768, &body));
    TEST_ASSERT_NULL(body);
    s_recv_timeouts = 0;

    free(text);
    text = NULL;
}

TEST_CASE("URI paths use decoded byte lengths and preserve literal plus signs", "[http_server]")
{
    char path[sizeof("/中文+?#")];
    const char *uri = "/%E4%B8%AD%E6%96%87+%3F%23?download=1";
    TEST_ASSERT_EQUAL(ESP_OK, http_server_uri_path_copy(uri, path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("/中文+?#", path);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, http_server_uri_path_copy(uri, path, sizeof(path) - 1));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, http_server_uri_path_copy("/x%00y", path, sizeof(path)));
    char query[] = "a+b%2Bc";
    http_server_url_decode_inplace(query);
    TEST_ASSERT_EQUAL_STRING("a b+c", query);
}
