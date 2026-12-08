/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mock_http_client.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_client.h"
#include "unity.h"

struct esp_http_client {
    esp_http_client_config_t config;
    char *url;
    const char *body;
    int body_length;
    int status;
    bool closed;
};

static atomic_uint s_active;
static atomic_uint s_calls;
static atomic_int_fast64_t s_time_offset;

int64_t __real_esp_timer_get_time(void);

int64_t __wrap_esp_timer_get_time(void)
{
    return __real_esp_timer_get_time() + atomic_load(&s_time_offset);
}

void mock_http_reset(void)
{
    atomic_store(&s_calls, 0);
    atomic_store(&s_time_offset, 0);
}

void mock_http_advance_time(int64_t us)
{
    atomic_fetch_add(&s_time_offset, us);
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
    TEST_ASSERT_NOT_NULL(client);
    client->closed = true;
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
    client->closed = false;
    client->status = 200;

    const char *location = NULL;
    const char *body = "a\0b";
    size_t length = 3;
    char *allocated = NULL;

    if (strstr(client->url, "/slow-file")) {
        emit_event(client, HTTP_EVENT_ON_HEADERS_COMPLETE, NULL, NULL, NULL, 0);
        for (unsigned chunk = 0; chunk < 13; ++chunk) {
            TEST_ASSERT_EQUAL(20000, client->config.timeout_ms);
            mock_http_advance_time(10000000);
            emit_event(client, HTTP_EVENT_ON_DATA, NULL, NULL, "x", 1);
            TEST_ASSERT_FALSE(client->closed);
        }
        return ESP_OK;
    } else if (strstr(client->url, "/job-deadline")) {
        TEST_ASSERT_TRUE(client->config.timeout_ms > 0 && client->config.timeout_ms <= 20000);
    } else if (strstr(client->url, "/redirect/relative")) {
        location = "../ok";
    } else if (strstr(client->url, "/redirect/denied")) {
        location = "https://denied.test/ok";
    } else if (strstr(client->url, "/redirect/cross")) {
        location = "https://other.test/ok";
    } else if (strstr(client->url, "/redirect/downgrade")) {
        location = "http://allowed.test/ok";
    } else if (strstr(client->url, "/redirect/post")) {
        location = "/check-get";
        client->status = 303;
    } else if (strstr(client->url, "/redirect/loop")) {
        location = "/redirect/loop";
    } else if (strstr(client->url, "/check-get")) {
        TEST_ASSERT_EQUAL(HTTP_METHOD_GET, client->config.method);
        TEST_ASSERT_EQUAL(0, client->body_length);
    } else if (strstr(client->url, "/echo")) {
        body = client->body ? client->body : "";
        length = (size_t)client->body_length;
    } else if (strstr(client->url, "/404")) {
        client->status = 404;
    } else if (strstr(client->url, "/empty")) {
        length = 0;
    } else if (strstr(client->url, "/large")) {
        length = 70000;
        allocated = malloc(length);
        TEST_ASSERT_NOT_NULL(allocated);
        memset(allocated, 'x', length);
        body = allocated;
    } else if (strstr(client->url, "/timeout")) {
        mock_http_advance_time(200000);
    } else if (strstr(client->url, "/transport")) {
        return ESP_FAIL;
    } else if (strstr(client->url, "skills-lab.esp-claw.com")) {
        if (strstr(client->url, "_metadata.json")) {
            body = "{\"files\":[\"launcher.json\",\"scripts/main.lua\",\"icon.bin\"]}";
        } else if (strstr(client->url, "launcher.json")) {
            body = "{\"schema_version\":1,\"id\":\"fixture\",\"entry\":\"scripts/main.lua\"}";
        } else if (strstr(client->url, "scripts/main.lua")) {
            body = "return true";
        } else if (strstr(client->url, "icon.bin")) {
            body = "image";
        } else {
            client->status = 404;
            body = "missing";
        }
        length = strlen(body);
    }

    if (location) {
        if (client->status != 303) {
            client->status = 302;
        }
        emit_event(client, HTTP_EVENT_ON_HEADER, "Location", location, NULL, 0);
        body = "intermediate";
        length = strlen(body);
    }
    emit_event(client, HTTP_EVENT_ON_HEADER, "Set-Cookie", "first", NULL, 0);
    emit_event(client, HTTP_EVENT_ON_HEADER, "Set-Cookie", "second", NULL, 0);
    if (strstr(client->url, "/headers-large")) {
        for (unsigned i = 0; i < 3000; ++i) {
            emit_event(client, HTTP_EVENT_ON_HEADER, "x-long", "value", NULL, 0);
        }
    }
    emit_event(client, HTTP_EVENT_ON_HEADERS_COMPLETE, NULL, NULL, NULL, 0);
    for (size_t i = 0; i < length; i += 1000) {
        int chunk = (int)(length - i > 1000 ? 1000 : length - i);
        emit_event(client, HTTP_EVENT_ON_DATA, NULL, NULL, body + i, chunk);
    }
    free(allocated);
    allocated = NULL;
    // Deliberately ignore callback return values like the IDF HTTP client parser does.
    return ESP_OK;
}
