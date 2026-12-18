/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mock_http_client.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"

struct esp_http_client {
    esp_http_client_config_t config;
    char *url;
    const char *body;
    int body_length;
    int status;
};

static atomic_uint s_active;
static atomic_bool s_inspect_pause;
static atomic_bool s_inspect_started;

void mock_http_reset(void)
{
    atomic_store(&s_inspect_pause, false);
    atomic_store(&s_inspect_started, false);
}

void mock_http_pause_inspection(bool pause)
{
    atomic_store(&s_inspect_started, false);
    atomic_store(&s_inspect_pause, pause);
}

bool mock_http_inspection_started(void)
{
    return atomic_load(&s_inspect_started);
}

unsigned mock_http_active(void)
{
    return atomic_load(&s_active);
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
                       const void *data,
                       int length)
{
    esp_http_client_event_t ev = {
        .event_id = id,
        .client = client,
        .user_data = client->config.user_data,
        .data = (void *)data,
        .data_len = length,
    };
    client->config.event_handler(&ev);
}

esp_err_t __wrap_esp_http_client_perform(esp_http_client_handle_t client)
{
    TEST_ASSERT_NOT_NULL(client);
    client->status = 200;

    cJSON *request = cJSON_ParseWithLength(client->body, (size_t)client->body_length);
    TEST_ASSERT_NOT_NULL(request);
    const char *model = cJSON_GetStringValue(cJSON_GetObjectItem(request, "model"));
    TEST_ASSERT_NOT_NULL(model);

    atomic_store(&s_inspect_started, true);
    while (atomic_load(&s_inspect_pause)) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    char *allocated = NULL;
    if (strcmp(model, "nul") == 0) {
        allocated = strdup("{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"a\\u0000b\"}]}]}");
    } else if (strcmp(model, "oversized") == 0) {
        allocated = malloc(150001);
        TEST_ASSERT_NOT_NULL(allocated);
        memset(allocated, 'x', 150000);
        allocated[150000] = '\0';
    } else {
        size_t len = strlen(model) + 128;
        allocated = malloc(len);
        TEST_ASSERT_NOT_NULL(allocated);
        snprintf(allocated, len, "{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"%s\"}]}]}", model);
    }
    cJSON_Delete(request);
    TEST_ASSERT_NOT_NULL(allocated);

    emit_event(client, HTTP_EVENT_ON_HEADERS_COMPLETE, NULL, 0);
    size_t length = strlen(allocated);
    for (size_t i = 0; i < length; i += 1000) {
        int chunk = (int)(length - i > 1000 ? 1000 : length - i);
        emit_event(client, HTTP_EVENT_ON_DATA, allocated + i, chunk);
    }
    free(allocated);
    allocated = NULL;
    return ESP_OK;
}
