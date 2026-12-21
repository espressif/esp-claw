/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mock_http_client.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MOCK_MAX_REPLIES  16
#define MOCK_MAX_RECORDS  16

typedef struct {
    http_event_handle_cb event_handler;
    void *user_data;
    mock_http_reply_t reply;
    size_t record_index;
    size_t read_offset;
    bool has_reply;
} mock_client_t;

static mock_http_reply_t s_replies[MOCK_MAX_REPLIES];
static size_t s_reply_head;
static size_t s_reply_tail;
static mock_http_recorded_t s_records[MOCK_MAX_RECORDS];
static size_t s_record_count;
static atomic_uint s_active;
static atomic_bool s_paused_flag;
static atomic_bool s_release_pause;

void mock_http_reset(void)
{
    for (size_t i = 0; i < s_record_count; ++i) {
        free(s_records[i].req_body);
        s_records[i].req_body = NULL;
    }
    memset(s_records, 0, sizeof(s_records));
    memset(s_replies, 0, sizeof(s_replies));
    s_reply_head = 0;
    s_reply_tail = 0;
    s_record_count = 0;
    atomic_store(&s_paused_flag, false);
    atomic_store(&s_release_pause, false);
}

void mock_http_enqueue_reply(const mock_http_reply_t *reply)
{
    if (s_reply_tail < MOCK_MAX_REPLIES && reply) {
        s_replies[s_reply_tail++] = *reply;
    }
}

void mock_http_release_pause(void)
{
    atomic_store(&s_release_pause, true);
}

bool mock_http_is_paused(void)
{
    return atomic_load(&s_paused_flag);
}

unsigned mock_http_active(void)
{
    return atomic_load(&s_active);
}

size_t mock_http_record_count(void)
{
    return s_record_count;
}

const mock_http_recorded_t *mock_http_record_at(size_t index)
{
    return (index < s_record_count) ? &s_records[index] : NULL;
}

esp_http_client_handle_t __wrap_esp_http_client_init(const esp_http_client_config_t *config)
{
    if (!config || !config->url || s_record_count >= MOCK_MAX_RECORDS) {
        return NULL;
    }
    mock_client_t *c = calloc(1, sizeof(*c));
    if (!c) {
        return NULL;
    }
    c->event_handler = config->event_handler;
    c->user_data = config->user_data;
    c->record_index = s_record_count++;
    strncpy(s_records[c->record_index].url, config->url, sizeof(s_records[c->record_index].url) - 1);
    if (s_reply_head < s_reply_tail) {
        c->reply = s_replies[s_reply_head++];
        c->has_reply = true;
    }
    atomic_fetch_add(&s_active, 1);
    return (esp_http_client_handle_t)c;
}

esp_err_t __wrap_esp_http_client_cleanup(esp_http_client_handle_t client)
{
    if (client) {
        atomic_fetch_sub(&s_active, 1);
        free(client);
    }
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_close(esp_http_client_handle_t client)
{
    (void)client;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout_ms)
{
    (void)client;
    (void)timeout_ms;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_method(esp_http_client_handle_t client, esp_http_client_method_t method)
{
    mock_client_t *c = (mock_client_t *)client;
    if (!c) {
        return ESP_ERR_INVALID_ARG;
    }
    s_records[c->record_index].method = (int)method;
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value)
{
    mock_client_t *c = (mock_client_t *)client;
    if (!c || !key || !value) {
        return ESP_ERR_INVALID_ARG;
    }
    mock_http_recorded_t *rec = &s_records[c->record_index];
    if (strcasecmp(key, "Authorization") == 0) {
        strncpy(rec->auth_header, value, sizeof(rec->auth_header) - 1);
    } else if (strcasecmp(key, "X-API-Key") == 0) {
        strncpy(rec->api_key_header, value, sizeof(rec->api_key_header) - 1);
    } else if (strcasecmp(key, "x-goog-api-key") == 0) {
        strncpy(rec->goog_api_key_header, value, sizeof(rec->goog_api_key_header) - 1);
    } else if (strcasecmp(key, "X-DashScope-Async") == 0) {
        strncpy(rec->dashscope_async_header, value, sizeof(rec->dashscope_async_header) - 1);
    } else if (strcasecmp(key, "Content-Type") == 0) {
        strncpy(rec->content_type, value, sizeof(rec->content_type) - 1);
    }
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_open(esp_http_client_handle_t client, int write_len)
{
    mock_client_t *c = (mock_client_t *)client;
    if (!c) {
        return ESP_ERR_INVALID_ARG;
    }
    s_records[c->record_index].open_write_len = write_len;
    return c->has_reply ? ESP_OK : ESP_FAIL;
}

int __wrap_esp_http_client_write(esp_http_client_handle_t client, const char *buffer, int len)
{
    mock_client_t *c = (mock_client_t *)client;
    if (!c || !buffer || len < 0) {
        return -1;
    }
    mock_http_recorded_t *rec = &s_records[c->record_index];
    uint8_t *grown = realloc(rec->req_body, rec->req_body_len + (size_t)len + 1);
    if (!grown) {
        return -1;
    }
    memcpy(grown + rec->req_body_len, buffer, (size_t)len);
    rec->req_body_len += (size_t)len;
    grown[rec->req_body_len] = '\0';
    rec->req_body = grown;
    return len;
}

int64_t __wrap_esp_http_client_fetch_headers(esp_http_client_handle_t client)
{
    mock_client_t *c = (mock_client_t *)client;
    if (!c || !c->has_reply) {
        return -1;
    }
    if (c->reply.pause_before_read) {
        atomic_store(&s_paused_flag, true);
        while (!atomic_load(&s_release_pause)) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        atomic_store(&s_paused_flag, false);
    }
    if (c->event_handler && c->reply.location) {
        esp_http_client_event_t ev = {
            .event_id = HTTP_EVENT_ON_HEADER,
            .client = client,
            .header_key = "Location",
            .header_value = (char *)c->reply.location,
            .user_data = c->user_data,
        };
        if (c->event_handler(&ev) != ESP_OK) {
            return -1;
        }
    }
    return (int64_t)c->reply.body_len;
}

int __wrap_esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    mock_client_t *c = (mock_client_t *)client;
    return (c && c->has_reply) ? c->reply.status_code : 0;
}

int __wrap_esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len)
{
    mock_client_t *c = (mock_client_t *)client;
    if (!c || !buffer || len <= 0 || !c->has_reply) {
        return -1;
    }
    if (c->read_offset >= c->reply.body_len) {
        return 0;
    }
    size_t avail = c->reply.body_len - c->read_offset;
    size_t take = (size_t)len;
    if (c->reply.chunk_size > 0 && c->reply.chunk_size < take) {
        take = c->reply.chunk_size;
    }
    if (take > avail) {
        take = avail;
    }
    memcpy(buffer, c->reply.body + c->read_offset, take);
    c->read_offset += take;
    return (int)take;
}
