/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Synthetic SDK transport. Deliberately ignores callback return codes like the SDK parser.
#include "esp_http_client.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <unistd.h>
#include <stdio.h>
#include "cJSON.h"
struct host_http_t {
    esp_http_client_config_t config;
    char *url;
    const char *body;
    int body_length, status;
    bool closed;
};
static atomic_uint active, calls;
static atomic_bool inspect_pause, inspect_started;
extern void host_advance_time(int64_t us);
void host_http_pause_inspection(bool pause)
{
    atomic_store(&inspect_started, false);
    atomic_store(&inspect_pause, pause);
}

bool host_http_inspection_started(void)
{
    return atomic_load(&inspect_started);
}

unsigned host_http_active(void)
{
    return atomic_load(&active);
}

unsigned host_http_calls(void)
{
    return atomic_load(&calls);
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(config->disable_auto_redirect);
    esp_http_client_handle_t c = calloc(1, sizeof(*c)); assert(c);
    c->config = *config; c->url = strdup(config->url); assert(c->url);
    atomic_fetch_add(&active, 1); return c;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    free(c->url);
    free(c);
    atomic_fetch_sub(&active, 1);
    return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    c->closed = true;
    return ESP_OK;
}

esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t c, int timeout)
{
    c->config.timeout_ms = timeout;
    return ESP_OK;
}

esp_err_t esp_http_client_set_url(esp_http_client_handle_t c, const char *url)
{
    free(c->url);
    c->url = strdup(url);
    assert(c->url);
    return ESP_OK;
}

esp_err_t esp_http_client_set_method(esp_http_client_handle_t c, esp_http_client_method_t method)
{
    c->config.method = method;
    return ESP_OK;
}

esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *body, int size)
{
    c->body = body;
    c->body_length = size;
    return ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    (void)c;
    assert(key && value);
    return ESP_OK;
}

int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    return c->status;
}

static void event(esp_http_client_handle_t c, esp_http_client_event_id_t id, const char *key, const char *value, const void *data, int length)
{
    esp_http_client_event_t ev = {.event_id = id, .client = c, .user_data = c->config.user_data, .header_key = key, .header_value = value, .data = (void *)data, .data_len = length};
    c->config.event_handler(&ev);
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t c)
{
    atomic_fetch_add(&calls, 1); c->closed = false; c->status = 200;
    const char *location = NULL, *body = "a\0b"; size_t length = 3;
    char *allocated = NULL;
    if (strstr(c->url, "/slow-file")) {
        event(c, HTTP_EVENT_ON_HEADERS_COMPLETE, NULL, NULL, NULL, 0);
        for (unsigned chunk = 0; chunk < 13; ++chunk) {
            assert(c->config.timeout_ms == 20000);
            host_advance_time(10000000);
            event(c, HTTP_EVENT_ON_DATA, NULL, NULL, "x", 1);
            assert(!c->closed);
        }
        return ESP_OK;
    } else if (strstr(c->url, "/job-deadline")) {
        assert(c->config.timeout_ms > 0 && c->config.timeout_ms <= 5000);
    } else if (strstr(c->url, "/redirect/relative")) {
        location = "../ok";
    } else if (strstr(c->url, "/redirect/denied")) {
        location = "https://denied.test/ok";
    } else if (strstr(c->url, "/redirect/cross")) {
        location = "https://other.test/ok";
    } else if (strstr(c->url, "/redirect/downgrade")) {
        location = "http://allowed.test/ok";
    } else if (strstr(c->url, "/redirect/post")) {
        location = "/check-get";
        c->status = 303;
    } else if (strstr(c->url, "/redirect/loop")) {
        location = "/redirect/loop";
    } else if (strstr(c->url, "/check-get")) {
        assert(c->config.method == HTTP_METHOD_GET);
        assert(!c->body_length);
    } else if (strstr(c->url, "/echo")) {
        body = c->body ? c->body : "";
        length = c->body_length;
    } else if (strstr(c->url, "/404")) {
        c->status = 404;
    } else if (strstr(c->url, "/empty")) {
        length = 0;
    } else if (strstr(c->url, "/large")) {
        length = 70000;
        allocated = malloc(length);
        assert(allocated);
        memset(allocated, 'x', length);
        body = allocated;
    } else if (strstr(c->url, "/timeout")) {
        host_advance_time(200000);
    } else if (strstr(c->url, "/transport")) {
        return ESP_FAIL;
    } else if (strstr(c->url, "skills-lab.esp-claw.com")) {
        if (strstr(c->url, "_metadata.json")) {
            body = "{\"files\":[\"launcher.json\",\"scripts/main.lua\",\"icon.bin\"]}";
        } else if (strstr(c->url, "launcher.json")) {
            body = "{\"schema_version\":1,\"id\":\"fixture\",\"entry\":\"scripts/main.lua\"}";
        } else if (strstr(c->url, "scripts/main.lua")) {
            body = "return true";
        } else if (strstr(c->url, "icon.bin")) {
            body = "image";
        } else {
            c->status = 404;
            body = "missing";
        }
        length = strlen(body);
    } else if (strstr(c->url, "/responses")) {
        cJSON *request = cJSON_Parse(c->body); assert(request);
        const char *model = cJSON_GetStringValue(cJSON_GetObjectItem(request, "model")); assert(model);
        atomic_store(&inspect_started, true);
        while (atomic_load(&inspect_pause)) {
            usleep(1000);
        }
        if (!strcmp(model, "nul")) {
            allocated = strdup("{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"a\\u0000b\"}]}]}");
        } else {
            assert(asprintf(&allocated, "{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"%s\"}]}]}", model) > 0);
        }
        if (!strcmp(model, "oversized")) {
            free(allocated);
            allocated = malloc(150001);
            assert(allocated);
            memset(allocated, 'x', 150000);
            allocated[150000] = 0;
        }
        cJSON_Delete(request); body = allocated; length = strlen(body);
    } else if (strstr(c->url, "api.search.brave.com") || strstr(c->url, "api.tavily.com") || strstr(c->url, "api.bochaai.com")) {
        bool brave = strstr(c->url, "api.search.brave.com"), bocha = strstr(c->url, "api.bochaai.com");
        bool malformed = strstr(c->url, "malformed"), redirect = strstr(c->url, "provider_redirect");
        if (!brave) {
            cJSON *input = cJSON_ParseWithLength(c->body, c->body_length); assert(input);
            const char *query = cJSON_GetStringValue(cJSON_GetObjectItem(input, "query")); assert(query);
            malformed = !strcmp(query, "malformed"); redirect = !strcmp(query, "provider_redirect");
            cJSON_Delete(input);
        }
        body = malformed ? "invalid" : bocha ? "{\"code\":200,\"data\":{\"webPages\":{\"value\":[{\"name\":\"title\",\"url\":\"https://source.test\",\"snippet\":\"a\\u0000b\"}]}}}" : brave ?
               "{\"web\":{\"results\":[{\"title\":\"title\",\"url\":\"https://source.test\",\"description\":\"a\\u0000b\"}]}}" :
               "{\"results\":[{\"title\":\"title\",\"url\":\"https://source.test\",\"content\":\"a\\u0000b\"}]}";
        length = strlen(body);
        if (redirect) {
            location = "https://allowed.test/ok";
        }
        if (strstr(c->url, "LONGQUERY")) {
            assert(strlen(c->url) > 1000);
        }
    }
    if (location) {
        if (c->status != 303) {
            c->status = 302;
        } event(c, HTTP_EVENT_ON_HEADER, "Location", location, NULL, 0);
        body = "intermediate";
        length = strlen(body);
    }
    event(c, HTTP_EVENT_ON_HEADER, "Set-Cookie", "first", NULL, 0);
    event(c, HTTP_EVENT_ON_HEADER, "Set-Cookie", "second", NULL, 0);
    if (strstr(c->url, "/headers-large")) {
        for (unsigned i = 0; i < 3000; ++i) {
            event(c, HTTP_EVENT_ON_HEADER, "x-long", "value", NULL, 0);
        }
    }
    event(c, HTTP_EVENT_ON_HEADERS_COMPLETE, NULL, NULL, NULL, 0);
    for (size_t i = 0; i < length; i += 1000) {
        event(c, HTTP_EVENT_ON_DATA, NULL, NULL, body + i, (int)(length - i > 1000 ? 1000 : length - i));
    }
    free(allocated);
    // A callback error must stay sticky even if perform() reports success.
    return ESP_OK;
}
