/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_im_session.h"
#include "claw_im_catalog.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "claw_im_session_internal.h"
#include <stdio.h>
#include <sys/time.h>
#include "freertos/semphr.h"
#include "nvs.h"

static const claw_execution_context_t s_agent_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "im-session"};
static const char *TAG = "claw_im_session";

#define CLAW_IM_SESSION_CURSOR_CAPACITY 32
#define CLAW_IM_SESSION_MESSAGE_BYTES (64 * 1024)
#define CLAW_IM_SESSION_CHANNEL_SIZE 32
#define CLAW_IM_SESSION_CHAT_ID_SIZE 96
#define CLAW_IM_SESSION_BINDING_MAGIC UINT32_C(0x43494D42)
#define CLAW_IM_SESSION_BINDING_VERSION 1

static const char *CLAW_IM_SESSION_NVS_KEY = "bindings";

typedef struct {
    bool occupied;
    bool open;
    char channel[CLAW_IM_SESSION_CHANNEL_SIZE];
    char chat_id[CLAW_IM_SESSION_CHAT_ID_SIZE];
    uint32_t session_id;
    uint32_t request_session_id;
    uint32_t request_id;
} claw_im_session_cursor_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
} claw_im_session_binding_header_t;

typedef struct {
    uint32_t session_id;
    char channel[CLAW_IM_SESSION_CHANNEL_SIZE];
    char chat_id[CLAW_IM_SESSION_CHAT_ID_SIZE];
} claw_im_session_binding_record_t;

_Static_assert(sizeof(claw_im_session_binding_header_t) == 8, "IM session binding header layout changed");
_Static_assert(sizeof(claw_im_session_binding_record_t) == 132, "IM session binding record layout changed");

struct claw_im_session_t {
    agent_host_handle_t agent;
    claw_im_catalog_handle_t catalog;
    claw_im_session_publish_fn publish;
    void *publish_ctx;
    char bindings_namespace[16];
    SemaphoreHandle_t mutex;
    claw_im_session_cursor_t cursors[CLAW_IM_SESSION_CURSOR_CAPACITY];
    bool bindings_loaded, bindings_dirty;
    uint64_t sequence;
};

static bool claw_im_session_key_valid(const char *channel, const char *chat_id)
{
    return channel && channel[0] && strlen(channel) < CLAW_IM_SESSION_CHANNEL_SIZE && chat_id && chat_id[0] &&
           strlen(chat_id) < CLAW_IM_SESSION_CHAT_ID_SIZE;
}

/* Must be called with h->mutex held. */
static esp_err_t claw_im_session_load_bindings_locked(claw_im_session_handle_t h)
{
    claw_im_session_binding_header_t *header;
    claw_im_session_binding_record_t *records;
    nvs_handle_t handle;
    void *blob = NULL;
    size_t blob_size = 0;
    size_t expected_size;
    esp_err_t err;

    if (h->bindings_loaded) {
        return ESP_OK;
    }

    err = nvs_open(h->bindings_namespace, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        h->bindings_loaded = true;
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "binding store open failed: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_get_blob(handle, CLAW_IM_SESSION_NVS_KEY, NULL, &blob_size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        h->bindings_loaded = true;
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "binding store size read failed: %s", esp_err_to_name(err));
        nvs_close(handle);
        return err;
    }
    if (blob_size < sizeof(*header) ||
            blob_size > sizeof(*header) + CLAW_IM_SESSION_CURSOR_CAPACITY * sizeof(*records)) {
        ESP_LOGE(TAG, "binding store has invalid size=%u", (unsigned)blob_size);
        nvs_close(handle);
        return ESP_ERR_INVALID_SIZE;
    }

    blob = malloc(blob_size);
    if (!blob) {
        nvs_close(handle);
        return ESP_ERR_NO_MEM;
    }
    err = nvs_get_blob(handle, CLAW_IM_SESSION_NVS_KEY, blob, &blob_size);
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "binding store read failed: %s", esp_err_to_name(err));
        free(blob);
        return err;
    }

    header = blob;
    if (header->magic != CLAW_IM_SESSION_BINDING_MAGIC || header->version != CLAW_IM_SESSION_BINDING_VERSION ||
            header->count > CLAW_IM_SESSION_CURSOR_CAPACITY) {
        ESP_LOGE(TAG, "binding store header invalid: magic=%" PRIx32 " version=%u count=%u", header->magic,
                 (unsigned)header->version, (unsigned)header->count);
        free(blob);
        return ESP_ERR_INVALID_STATE;
    }
    expected_size = sizeof(*header) + header->count * sizeof(*records);
    if (blob_size != expected_size) {
        ESP_LOGE(TAG, "binding store length mismatch: actual=%u expected=%u", (unsigned)blob_size,
                 (unsigned)expected_size);
        free(blob);
        return ESP_ERR_INVALID_SIZE;
    }

    records = (claw_im_session_binding_record_t *)(header + 1);
    memset(h->cursors, 0, sizeof(h->cursors));
    for (size_t i = 0; i < header->count; i++) {
        const claw_im_session_binding_record_t *record = &records[i];

        if (record->session_id == 0 || !memchr(record->channel, '\0', sizeof(record->channel)) ||
                !memchr(record->chat_id, '\0', sizeof(record->chat_id)) ||
                !claw_im_session_key_valid(record->channel, record->chat_id)) {
            ESP_LOGE(TAG, "binding store record %u is invalid", (unsigned)i);
            memset(h->cursors, 0, sizeof(h->cursors));
            free(blob);
            return ESP_ERR_INVALID_STATE;
        }
        for (size_t j = 0; j < i; j++) {
            if (strcmp(h->cursors[j].channel, record->channel) == 0 &&
                    strcmp(h->cursors[j].chat_id, record->chat_id) == 0) {
                ESP_LOGE(TAG, "binding store record %u is duplicated", (unsigned)i);
                memset(h->cursors, 0, sizeof(h->cursors));
                free(blob);
                return ESP_ERR_INVALID_STATE;
            }
        }
        h->cursors[i].occupied = true;
        h->cursors[i].session_id = record->session_id;
        strlcpy(h->cursors[i].channel, record->channel, sizeof(h->cursors[i].channel));
        strlcpy(h->cursors[i].chat_id, record->chat_id, sizeof(h->cursors[i].chat_id));
    }

    ESP_LOGI(TAG, "restored %u persistent IM session bindings", (unsigned)header->count);
    free(blob);
    h->bindings_loaded = true;
    return ESP_OK;
}

/* Must be called with h->mutex held. */
static esp_err_t claw_im_session_save_bindings_locked(claw_im_session_handle_t h)
{
    claw_im_session_binding_header_t *header;
    claw_im_session_binding_record_t *records;
    nvs_handle_t handle;
    void *blob;
    size_t count = 0;
    size_t blob_size;
    bool nvs_opened = false;
    esp_err_t err;

    for (size_t i = 0; i < CLAW_IM_SESSION_CURSOR_CAPACITY; i++) {
        if (h->cursors[i].occupied && h->cursors[i].session_id != 0) {
            count++;
        }
    }
    blob_size = sizeof(*header) + count * sizeof(*records);
    blob = calloc(1, blob_size);
    if (!blob) {
        return ESP_ERR_NO_MEM;
    }

    header = blob;
    header->magic = CLAW_IM_SESSION_BINDING_MAGIC;
    header->version = CLAW_IM_SESSION_BINDING_VERSION;
    header->count = (uint16_t)count;
    records = (claw_im_session_binding_record_t *)(header + 1);
    count = 0;
    for (size_t i = 0; i < CLAW_IM_SESSION_CURSOR_CAPACITY; i++) {
        const claw_im_session_cursor_t *cursor = &h->cursors[i];

        if (!cursor->occupied || cursor->session_id == 0) {
            continue;
        }
        records[count].session_id = cursor->session_id;
        strlcpy(records[count].channel, cursor->channel, sizeof(records[count].channel));
        strlcpy(records[count].chat_id, cursor->chat_id, sizeof(records[count].chat_id));
        count++;
    }

    err = nvs_open(h->bindings_namespace, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        nvs_opened = true;
        err = nvs_set_blob(handle, CLAW_IM_SESSION_NVS_KEY, blob, blob_size);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "binding store write failed: %s", esp_err_to_name(err));
    }
    if (nvs_opened) {
        nvs_close(handle);
    }
    free(blob);
    if (err == ESP_OK) {
        h->bindings_dirty = false;
    }
    return err;
}

/* Must be called with h->mutex held. */
static esp_err_t claw_im_session_persist_bindings_locked(claw_im_session_handle_t h)
{
    h->bindings_dirty = true;
    return claw_im_session_save_bindings_locked(h);
}

static esp_err_t claw_im_session_lock(claw_im_session_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err;
    xSemaphoreTake(h->mutex, portMAX_DELAY);
    err = claw_im_session_load_bindings_locked(h);
    if (err == ESP_OK && h->bindings_dirty) {
        err = claw_im_session_save_bindings_locked(h);
    }
    if (err != ESP_OK) {
        xSemaphoreGive(h->mutex);
    }
    return err;
}

static void claw_im_session_unlock(claw_im_session_handle_t h)
{
    xSemaphoreGive(h->mutex);
}

/* Must be called with h->mutex held. */
static claw_im_session_cursor_t *claw_im_session_find_locked(claw_im_session_handle_t h, const char *channel,
                                                             const char *chat_id)
{
    for (size_t i = 0; i < CLAW_IM_SESSION_CURSOR_CAPACITY; i++) {
        claw_im_session_cursor_t *cursor = &h->cursors[i];

        if (cursor->occupied && strcmp(cursor->channel, channel) == 0 && strcmp(cursor->chat_id, chat_id) == 0) {
            return cursor;
        }
    }
    return NULL;
}

/* Must be called with h->mutex held. */
static claw_im_session_cursor_t *claw_im_session_allocate_locked(claw_im_session_handle_t h)
{
    for (size_t i = 0; i < CLAW_IM_SESSION_CURSOR_CAPACITY; i++) {
        if (!h->cursors[i].occupied) {
            return &h->cursors[i];
        }
    }
    return NULL;
}

static const char *claw_im_session_xml_entity(char value)
{
    switch (value) {
    case '&':
        return "&amp;";
    case '<':
        return "&lt;";
    case '>':
        return "&gt;";
    case '"':
        return "&quot;";
    case '\'':
        return "&apos;";
    default:
        return NULL;
    }
}

static bool claw_im_session_xml_escaped_size(const char *value, size_t *out_size)
{
    size_t size = 0;

    if (!value || !out_size) {
        return false;
    }
    while (*value) {
        const char *entity = claw_im_session_xml_entity(*value++);
        size_t part_size = entity ? strlen(entity) : 1;

        if (part_size > SIZE_MAX - size) {
            return false;
        }
        size += part_size;
    }
    *out_size = size;
    return true;
}

static char *claw_im_session_xml_escape_into(char *out, const char *value)
{
    while (*value) {
        const char *entity = claw_im_session_xml_entity(*value++);

        if (entity) {
            size_t entity_size = strlen(entity);

            memcpy(out, entity, entity_size);
            out += entity_size;
        } else {
            *out++ = value[-1];
        }
    }
    return out;
}

static bool claw_im_session_add_size(size_t *total, size_t value)
{
    if (value > SIZE_MAX - *total) {
        return false;
    }
    *total += value;
    return true;
}

static esp_err_t claw_im_session_wrap_message(const char *channel, const char *chat_id, const char *text,
                                              char **out_message)
{
    static const char open[] = "<message channel=\"";
    static const char chat_id_open[] = "\" chat_id=\"";
    static const char body_open[] = "\">\n";
    static const char close[] = "\n</message>";
    size_t channel_size;
    size_t chat_id_size;
    size_t text_size;
    size_t total_size = 1;
    char *message;
    char *cursor;

    if (!channel || !chat_id || !text || !out_message) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_message = NULL;
    if (!claw_im_session_xml_escaped_size(channel, &channel_size) ||
            !claw_im_session_xml_escaped_size(chat_id, &chat_id_size) ||
            !claw_im_session_xml_escaped_size(text, &text_size) ||
            !claw_im_session_add_size(&total_size, sizeof(open) - 1) ||
            !claw_im_session_add_size(&total_size, channel_size) ||
            !claw_im_session_add_size(&total_size, sizeof(chat_id_open) - 1) ||
            !claw_im_session_add_size(&total_size, chat_id_size) ||
            !claw_im_session_add_size(&total_size, sizeof(body_open) - 1) ||
            !claw_im_session_add_size(&total_size, text_size) ||
            !claw_im_session_add_size(&total_size, sizeof(close) - 1)) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (total_size > CLAW_IM_SESSION_MESSAGE_BYTES + 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    message = malloc(total_size);
    if (!message) {
        return ESP_ERR_NO_MEM;
    }
    cursor = message;
    memcpy(cursor, open, sizeof(open) - 1);
    cursor += sizeof(open) - 1;
    cursor = claw_im_session_xml_escape_into(cursor, channel);
    memcpy(cursor, chat_id_open, sizeof(chat_id_open) - 1);
    cursor += sizeof(chat_id_open) - 1;
    cursor = claw_im_session_xml_escape_into(cursor, chat_id);
    memcpy(cursor, body_open, sizeof(body_open) - 1);
    cursor += sizeof(body_open) - 1;
    cursor = claw_im_session_xml_escape_into(cursor, text);
    memcpy(cursor, close, sizeof(close) - 1);
    cursor += sizeof(close) - 1;
    *cursor = '\0';
    *out_message = message;
    return ESP_OK;
}

esp_err_t claw_im_session_publish_message(claw_im_session_handle_t h, const char *source, const char *channel,
                                          const char *chat_id, claw_agent_session_persistence_t persistence,
                                          const char *text, const char *sender_id, const char *message_id)
{
    if (!h || !source || !source[0] || !claw_im_session_key_valid(channel, chat_id) || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(text) > CLAW_IM_SESSION_MESSAGE_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    claw_event_t *event = calloc(1, sizeof(*event));
    if (!event) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_ERR_INVALID_SIZE;
    char *wrapped = NULL;
    if (strlen(source) >= sizeof(event->source) || strlen(channel) >= sizeof(event->source_channel) ||
            (sender_id && strlen(sender_id) >= sizeof(event->sender_id)) ||
            (message_id && strlen(message_id) >= sizeof(event->message_id))) {
        goto done;
    }
    claw_im_session_input_t input = {0};
    if (!claw_im_session_command_matches(text)) {
        err = claw_im_session_wrap_message(channel, chat_id, text, &wrapped);
        if (err != ESP_OK) {
            goto done;
        }
        err = claw_im_session_prepare_input(h, channel, chat_id, persistence, &input);
        if (err != ESP_OK) {
            goto done;
        }
        if (h->catalog && persistence == CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT) {
            esp_err_t note = claw_im_catalog_note(h->catalog, input.session_id, channel, chat_id, text);
            if (note != ESP_OK) {
                ESP_LOGW(TAG, "Cannot update session catalog: %s", esp_err_to_name(note));
            }
        }
    }
    err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        goto done;
    }
    uint64_t sequence = ++h->sequence;
    claw_im_session_unlock(h);
    snprintf(event->event_id, sizeof(event->event_id), "im-%s-%" PRIu64, h->bindings_namespace, sequence);
    strcpy(event->source, source);
    strcpy(event->source_channel, channel);
    strcpy(event->chat_id, chat_id);
    strcpy(event->event_type, "message");
    strcpy(event->content_type, "text");
    if (sender_id) {
        strcpy(event->sender_id, sender_id);
    }
    if (message_id) {
        strcpy(event->message_id, message_id);
        strcpy(event->correlation_id, message_id);
    }
    struct timeval now;
    gettimeofday(&now, NULL);
    event->timestamp_ms = (int64_t)now.tv_sec * 1000 + now.tv_usec / 1000;
    event->session_id = input.session_id;
    event->request_id = input.request_id;
    event->session_policy = CLAW_SESSION_POLICY_CHAT;
    event->text = wrapped && !input.request_id ? wrapped : (char *)text;
    err = h->publish(event, h->publish_ctx);
done:
    free(wrapped);
    free(event);
    return err;
}

esp_err_t claw_im_session_get_selected(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                       uint32_t *out_session_id)
{
    claw_im_session_cursor_t *cursor;
    esp_err_t err;

    if (!claw_im_session_key_valid(channel, chat_id) || !out_session_id) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_session_id = 0;
    err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    cursor = claw_im_session_find_locked(h, channel, chat_id);
    if (!cursor || cursor->session_id == 0) {
        claw_im_session_unlock(h);
        return ESP_ERR_NOT_FOUND;
    }
    *out_session_id = cursor->session_id;
    claw_im_session_unlock(h);
    return ESP_OK;
}

esp_err_t claw_im_session_prepare_input(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                        claw_agent_session_persistence_t persistence,
                                        claw_im_session_input_t *out_input)
{
    claw_im_session_cursor_t *cursor;
    uint32_t session_id;
    esp_err_t err;

    if (!claw_im_session_key_valid(channel, chat_id) || !out_input) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_input, 0, sizeof(*out_input));
    err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    cursor = claw_im_session_find_locked(h, channel, chat_id);
    if (cursor && cursor->request_id != 0) {
        if (cursor->request_session_id == 0) {
            claw_im_session_unlock(h);
            return ESP_ERR_INVALID_STATE;
        }
        out_input->session_id = cursor->request_session_id;
        out_input->request_id = cursor->request_id;
        claw_im_session_unlock(h);
        return ESP_OK;
    }

    if (cursor && cursor->session_id != 0 && !cursor->open) {
        err = agent_host_session_open(h->agent, &s_agent_context, cursor->session_id);
        if (err == ESP_OK) {
            cursor->open = true;
        } else if (err == ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "discarding stale binding session=%" PRIu32 " channel=%s chat=%s", cursor->session_id,
                     channel, chat_id);
            cursor->session_id = 0;
            cursor->open = false;
            err = claw_im_session_persist_bindings_locked(h);
            if (err != ESP_OK) {
                claw_im_session_unlock(h);
                return err;
            }
        } else {
            claw_im_session_unlock(h);
            return err;
        }
    }

    if (!cursor || cursor->session_id == 0) {
        claw_im_session_cursor_t *allocated = cursor;

        if (!allocated) {
            allocated = claw_im_session_allocate_locked(h);
        }
        if (!allocated) {
            claw_im_session_unlock(h);
            return ESP_ERR_NO_MEM;
        }
        err = agent_host_session_create(h->agent, &s_agent_context, persistence, &session_id);
        if (err != ESP_OK) {
            claw_im_session_unlock(h);
            return err;
        }
        err = agent_host_session_open(h->agent, &s_agent_context, session_id);
        if (err != ESP_OK) {
            claw_im_session_unlock(h);
            esp_err_t cleanup_err = agent_host_session_delete(h->agent, &s_agent_context, session_id);

            if (cleanup_err != ESP_OK) {
                ESP_LOGW(TAG, "failed to delete unopened session=%" PRIu32 " err=%s", session_id,
                         esp_err_to_name(cleanup_err));
            }
            return err;
        }
        cursor = allocated;
        if (!cursor->occupied) {
            memset(cursor, 0, sizeof(*cursor));
            cursor->occupied = true;
            strlcpy(cursor->channel, channel, sizeof(cursor->channel));
            strlcpy(cursor->chat_id, chat_id, sizeof(cursor->chat_id));
        }
        cursor->session_id = session_id;
        cursor->open = true;
        err = claw_im_session_persist_bindings_locked(h);
        if (err != ESP_OK) {
            claw_im_session_unlock(h);
            return err;
        }
        ESP_LOGI(TAG, "created session=%" PRIu32 " channel=%s chat=%s", session_id, channel, chat_id);
    }

    out_input->session_id = cursor->session_id;
    claw_im_session_unlock(h);
    return ESP_OK;
}

esp_err_t claw_im_session_select(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                 uint32_t session_id)
{
    claw_im_session_cursor_t *cursor;
    esp_err_t err;

    if (!claw_im_session_key_valid(channel, chat_id) || session_id == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    cursor = claw_im_session_find_locked(h, channel, chat_id);
    if (!cursor) {
        cursor = claw_im_session_allocate_locked(h);
    }
    if (!cursor) {
        claw_im_session_unlock(h);
        return ESP_ERR_NO_MEM;
    }
    // Validate/open before mutating the binding. Agent open does not invoke host callbacks.
    err = agent_host_session_open(h->agent, &s_agent_context, session_id);
    if (err != ESP_OK) {
        claw_im_session_unlock(h);
        return err;
    }
    if (!cursor->occupied) {
        memset(cursor, 0, sizeof(*cursor));
        cursor->occupied = true;
        strlcpy(cursor->channel, channel, sizeof(cursor->channel));
        strlcpy(cursor->chat_id, chat_id, sizeof(cursor->chat_id));
    }
    cursor->open = true;
    cursor->session_id = session_id;
    cursor->request_session_id = 0;
    cursor->request_id = 0;
    err = claw_im_session_persist_bindings_locked(h);
    claw_im_session_unlock(h);
    return err;
}

esp_err_t claw_im_session_mark_closed(claw_im_session_handle_t h, uint32_t session_id)
{
    esp_err_t err;

    if (session_id == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    for (size_t i = 0; i < CLAW_IM_SESSION_CURSOR_CAPACITY; i++) {
        claw_im_session_cursor_t *cursor = &h->cursors[i];

        if (!cursor->occupied) {
            continue;
        }
        if (cursor->session_id == session_id) {
            cursor->open = false;
        }
        if (cursor->request_session_id == session_id) {
            cursor->request_session_id = 0;
            cursor->request_id = 0;
        }
    }
    claw_im_session_unlock(h);
    return ESP_OK;
}

esp_err_t claw_im_session_forget(claw_im_session_handle_t h, uint32_t session_id)
{
    bool binding_changed = false;
    esp_err_t err;

    if (session_id == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    for (size_t i = 0; i < CLAW_IM_SESSION_CURSOR_CAPACITY; i++) {
        claw_im_session_cursor_t *cursor = &h->cursors[i];

        if (!cursor->occupied) {
            continue;
        }
        if (cursor->session_id == session_id) {
            cursor->session_id = 0;
            cursor->open = false;
            binding_changed = true;
        }
        if (cursor->request_session_id == session_id) {
            cursor->request_session_id = 0;
            cursor->request_id = 0;
        }
        if (cursor->session_id == 0 && cursor->request_session_id == 0) {
            memset(cursor, 0, sizeof(*cursor));
        }
    }
    if (binding_changed) {
        err = claw_im_session_persist_bindings_locked(h);
    }
    claw_im_session_unlock(h);
    return err;
}

esp_err_t claw_im_session_note_input_request(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                             uint32_t session_id, uint32_t request_id)
{
    bool binding_changed = false;
    claw_im_session_cursor_t *cursor;
    esp_err_t err;

    if (!claw_im_session_key_valid(channel, chat_id) || session_id == 0 || request_id == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    cursor = claw_im_session_find_locked(h, channel, chat_id);
    if (!cursor) {
        cursor = claw_im_session_allocate_locked(h);
        if (!cursor) {
            claw_im_session_unlock(h);
            return ESP_ERR_NO_MEM;
        }
        memset(cursor, 0, sizeof(*cursor));
        cursor->occupied = true;
        strlcpy(cursor->channel, channel, sizeof(cursor->channel));
        strlcpy(cursor->chat_id, chat_id, sizeof(cursor->chat_id));
    }
    if (cursor->session_id == 0) {
        cursor->session_id = session_id;
        cursor->open = true;
        binding_changed = true;
    } else if (cursor->session_id == session_id) {
        cursor->open = true;
    }
    cursor->request_session_id = session_id;
    cursor->request_id = request_id;
    if (binding_changed) {
        err = claw_im_session_persist_bindings_locked(h);
    }
    claw_im_session_unlock(h);
    return err;
}

esp_err_t claw_im_session_get_input_request(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                            uint32_t session_id, uint32_t *request_id)
{
    if (!h || !claw_im_session_key_valid(channel, chat_id) || !session_id || !request_id) {
        return ESP_ERR_INVALID_ARG;
    }
    *request_id = 0;
    esp_err_t err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    claw_im_session_cursor_t *cursor = claw_im_session_find_locked(h, channel, chat_id);
    if (cursor && cursor->request_session_id == session_id) {
        *request_id = cursor->request_id;
    }
    claw_im_session_unlock(h);
    return ESP_OK;
}

esp_err_t claw_im_session_clear_input_request(claw_im_session_handle_t h, uint32_t session_id, uint32_t request_id)
{
    esp_err_t err;

    if (session_id == 0 || request_id == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    for (size_t i = 0; i < CLAW_IM_SESSION_CURSOR_CAPACITY; i++) {
        if (h->cursors[i].occupied && h->cursors[i].request_session_id == session_id &&
                h->cursors[i].request_id == request_id) {
            h->cursors[i].request_session_id = 0;
            h->cursors[i].request_id = 0;
        }
    }
    claw_im_session_unlock(h);
    return ESP_OK;
}

esp_err_t claw_im_session_clear_session_input(claw_im_session_handle_t h, uint32_t session_id)
{
    esp_err_t err;

    if (session_id == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    for (size_t i = 0; i < CLAW_IM_SESSION_CURSOR_CAPACITY; i++) {
        if (h->cursors[i].occupied && h->cursors[i].request_session_id == session_id) {
            h->cursors[i].request_session_id = 0;
            h->cursors[i].request_id = 0;
        }
    }
    claw_im_session_unlock(h);
    return ESP_OK;
}

esp_err_t claw_im_session_create(const claw_im_session_config_t *config, claw_im_session_handle_t *out)
{
    if (!config || !out || !config->agent || !config->publish || !config->bindings_namespace ||
            !config->bindings_namespace[0] || strlen(config->bindings_namespace) >= 16) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_im_session_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->agent = config->agent;
    h->catalog = config->catalog;
    h->publish = config->publish;
    h->publish_ctx = config->publish_ctx;
    strcpy(h->bindings_namespace, config->bindings_namespace);
    h->mutex = xSemaphoreCreateMutex();
    if (!h->mutex) {
        free(h);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        vSemaphoreDelete(h->mutex);
        free(h);
        return err;
    }
    claw_im_session_unlock(h);
    *out = h;
    return ESP_OK;
}

esp_err_t claw_im_session_delete(claw_im_session_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    esp_err_t err = claw_im_session_lock(h);
    if (err != ESP_OK) {
        return err;
    }
    claw_im_session_unlock(h);
    vSemaphoreDelete(h->mutex);
    free(h);
    return ESP_OK;
}

esp_err_t claw_im_session_command(claw_im_session_handle_t h, const claw_execution_context_t *ctx, const char *message,
                                  char *output, size_t output_size)
{
    if (!h || !ctx || !message || !output) {
        return ESP_ERR_INVALID_ARG;
    }
    if (output_size < CLAW_IM_SESSION_COMMAND_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    output[0] = 0;
    return claw_im_session_command_run(h, h->agent, ctx, message, output, output_size);
}
