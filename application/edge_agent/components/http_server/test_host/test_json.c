/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char *response;
static size_t length, chunks;
static bool completed, fail_send;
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
    if (fail_send) {
        return ESP_FAIL;
    }
    if (!bytes) {
        completed = true;
        return ESP_OK;
    }
    assert(size <= 512); ++chunks;
    char *next = realloc(response, length + size + 1); assert(next); response = next;
    memcpy(response + length, bytes, size); length += size; response[length] = 0;
    return ESP_OK;
}

int httpd_req_recv(httpd_req_t *req, char *out, size_t size)
{
    size_t remaining = req->content_len - req->cursor;
    if (size > remaining) {
        size = remaining;
    }
    memcpy(out, req->input + req->cursor, size); req->cursor += size; return (int)size;
}

int main(void)
{
    char *text = malloc(32769); assert(text);
    for (size_t i = 0; i < 32768; ++i) {
        text[i] = i % 32 ? 'x' : '\n';
    }
    text[32768] = 0;
    cJSON *root = cJSON_CreateObject(); assert(root);
    cJSON_AddStringToObject(root, "text", text);
    cJSON_AddStringToObject(root, "quote\"\\", "你好\t\r\"\\");
    cJSON_AddNumberToObject(root, "number", 4294967295.0);
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON *array = cJSON_AddArrayToObject(root, "array");
    cJSON_AddItemToArray(array, cJSON_CreateNull());
    cJSON_AddItemToArray(array, cJSON_CreateNumber(-1.25e-100));
    httpd_req_t req = {0};
    assert(http_server_send_json_response(&req, root) == ESP_OK && completed && chunks > 64);
    cJSON *parsed = cJSON_Parse(response); assert(parsed);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(parsed, "text")), text));
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(parsed, "quote\"\\")), "你好\t\r\"\\"));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(parsed, "number")) == 4294967295.0);
    assert(cJSON_IsNull(cJSON_GetArrayItem(cJSON_GetObjectItem(parsed, "array"), 0)));
    cJSON_Delete(parsed); free(response); response = NULL; length = 0;
    fail_send = true; root = cJSON_CreateString(text);
    assert(http_server_send_json_response(&req, root) == ESP_FAIL);
    fail_send = false;
    const char *invalid[] = {"{\"x\":\"\\u0000\"}", "{} trailing", "[[[[[[[[[[[[[[[[[0]]]]]]]]]]]]]]]]]"}; // excessive depth
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        req = (httpd_req_t) {
            .input = invalid[i], .content_len = (int)strlen(invalid[i])
        };
        assert(http_server_parse_json_body(&req, &parsed) == ESP_ERR_INVALID_RESPONSE);
    }
    const char *valid = "{\"text\":\"你好\",\"ok\":true}";
    req = (httpd_req_t) {
        .input = valid, .content_len = (int)strlen(valid)
    };
    assert(http_server_parse_json_body(&req, &parsed) == ESP_OK);
    cJSON_Delete(parsed);
    char *body = NULL;
    req = (httpd_req_t) {
        .input = text, .content_len = 32768
    };
    assert(http_server_read_body(&req, 32767, &body) == ESP_ERR_INVALID_SIZE && !body);
    req = (httpd_req_t) {
        .input = "", .content_len = 0
    };
    assert(http_server_read_body(&req, 32768, &body) == ESP_ERR_INVALID_ARG && !body);
    req = (httpd_req_t) {
        .input = text, .content_len = 32768
    };
    assert(http_server_read_body(&req, 32768, &body) == ESP_OK && strlen(body) == 32768 && !strcmp(body, text));
    free(body); free(text);
    puts("PASS: bounded streaming JSON, escaping, large strings, failed sends and strict input limits");
}
