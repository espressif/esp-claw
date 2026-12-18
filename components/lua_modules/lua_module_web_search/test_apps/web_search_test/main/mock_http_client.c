/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mock_http_client.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_client.h"
#include "unity.h"

struct esp_http_client {
    esp_http_client_config_t config;
    char *url;
    const char *body;
    int body_length;
    int status;
};

static atomic_uint s_active;
static atomic_uint s_calls;

void mock_http_reset(void)
{
    atomic_store(&s_calls, 0);
}

unsigned mock_http_active(void)
{
    return atomic_load(&s_active);
}

unsigned mock_http_calls(void)
{
    return atomic_load(&s_calls);
}

esp_http_client_handle_t __wrap_esp_http_client_init(const esp_http_client_config_t *config)
{
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_TRUE(config->disable_auto_redirect);
    esp_http_client_handle_t client = calloc(1, sizeof(*client));
    TEST_ASSERT_NOT_NULL(client);
    client->config = *config;
    client->url = strdup(config->url);
    TEST_ASSERT_NOT_NULL(client->url);
    atomic_fetch_add(&s_active, 1);
    return client;
}

esp_err_t __wrap_esp_http_client_cleanup(esp_http_client_handle_t client)
{
    if (client) {
        free(client->url);
        client->url = NULL;
        free(client);
        atomic_fetch_sub(&s_active, 1);
    }
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_close(esp_http_client_handle_t client)
{
    (void)client;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout)
{
    TEST_ASSERT_NOT_NULL(client);
    client->config.timeout_ms = timeout;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_url(esp_http_client_handle_t client, const char *url)
{
    TEST_ASSERT_NOT_NULL(client);
    char *copy = strdup(url);
    TEST_ASSERT_NOT_NULL(copy);
    free(client->url);
    client->url = copy;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_method(esp_http_client_handle_t client, esp_http_client_method_t method)
{
    TEST_ASSERT_NOT_NULL(client);
    client->config.method = method;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_post_field(esp_http_client_handle_t client, const char *body, int size)
{
    TEST_ASSERT_NOT_NULL(client);
    client->body = body;
    client->body_length = size;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value)
{
    (void)client;
    TEST_ASSERT_NOT_NULL(key);
    TEST_ASSERT_NOT_NULL(value);
    return ESP_OK;
}

int __wrap_esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    TEST_ASSERT_NOT_NULL(client);
    return client->status;
}

static void emit_event(esp_http_client_handle_t client,
                       esp_http_client_event_id_t id,
                       const char *key,
                       const char *value,
                       const void *data,
                       int length)
{
    esp_http_client_event_t ev = {
        .event_id = id,
        .client = client,
        .user_data = client->config.user_data,
        .header_key = (char *)key,
        .header_value = (char *)value,
        .data = (void *)data,
        .data_len = length,
    };
    client->config.event_handler(&ev);
}

esp_err_t __wrap_esp_http_client_perform(esp_http_client_handle_t client)
{
    TEST_ASSERT_NOT_NULL(client);
    atomic_fetch_add(&s_calls, 1);
    client->status = 200;

    bool brave = strstr(client->url, "api.search.brave.com") != NULL;
    bool bocha = strstr(client->url, "api.bochaai.com") != NULL;
    bool malformed = strstr(client->url, "malformed") != NULL;
    bool redirect = strstr(client->url, "provider_redirect") != NULL;
    if (!brave) {
        cJSON *input = cJSON_ParseWithLength(client->body, (size_t)client->body_length);
        TEST_ASSERT_NOT_NULL(input);
        const char *query = cJSON_GetStringValue(cJSON_GetObjectItem(input, "query"));
        TEST_ASSERT_NOT_NULL(query);
        malformed = strcmp(query, "malformed") == 0;
        redirect = strcmp(query, "provider_redirect") == 0;
        cJSON_Delete(input);
    }
    if (strstr(client->url, "LONGQUERY")) {
        TEST_ASSERT_GREATER_THAN(1000, (int)strlen(client->url));
    }

    const char *body = malformed ? "invalid" :
                       bocha ? "{\"code\":200,\"data\":{\"webPages\":{\"value\":[{\"name\":\"title\",\"url\":\"https://source.test\",\"snippet\":\"a\\u0000b\"}]}}}" :
                       brave ? "{\"web\":{\"results\":[{\"title\":\"title\",\"url\":\"https://source.test\",\"description\":\"a\\u0000b\"}]}}" :
                       "{\"results\":[{\"title\":\"title\",\"url\":\"https://source.test\",\"content\":\"a\\u0000b\"}]}";
    if (redirect) {
        client->status = 302;
        emit_event(client, HTTP_EVENT_ON_HEADER, "Location", "https://allowed.test/ok", NULL, 0);
        body = "intermediate";
    }
    emit_event(client, HTTP_EVENT_ON_HEADERS_COMPLETE, NULL, NULL, NULL, 0);
    emit_event(client, HTTP_EVENT_ON_DATA, NULL, NULL, body, (int)strlen(body));
    return ESP_OK;
}
