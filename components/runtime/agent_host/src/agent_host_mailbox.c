/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "agent_host_mailbox.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#define CLI_SESSION_LIMIT 32
#define CLI_EVENT_LIMIT 16
#define CLI_EVENT_BYTES (128 * 1024)
typedef struct {
    uint32_t id;
    bool closed;
    esp_err_t error;
} session_t;
typedef struct {
    uint64_t sequence;
    size_t bytes;
    agent_host_mailbox_event_t event;
} item_t;
struct agent_host_mailbox_t {
    SemaphoreHandle_t lock, ready;
    session_t sessions[CLI_SESSION_LIMIT];
    item_t items[CLI_EVENT_LIMIT];
    uint64_t next_sequence;
    size_t bytes;
};
static session_t *find(agent_host_mailbox_handle_t h, uint32_t id)
{
    for (size_t i = 0; i < CLI_SESSION_LIMIT; ++i) {
        if (h->sessions[i].id == id) {
            return &h->sessions[i];
        }
    }
    return NULL;
}

void agent_host_mailbox_event_free(agent_host_mailbox_event_t *event)
{
    if (event) {
        free(event->text);
        memset(event, 0, sizeof(*event));
    }
}

static void discard(agent_host_mailbox_handle_t h, uint32_t id)
{
    for (size_t i = 0; i < CLI_EVENT_LIMIT; ++i) {
        item_t *item = &h->items[i];
        if (item->sequence && item->event.session_id == id) {
            h->bytes -= item->bytes;
            agent_host_mailbox_event_free(&item->event);
            memset(item, 0, sizeof(*item));
        }
    }
}

esp_err_t agent_host_mailbox_create(agent_host_mailbox_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = calloc(1, sizeof(**out));
    if (!*out) {
        return ESP_ERR_NO_MEM;
    }
    (*out)->lock = xSemaphoreCreateMutex();
    (*out)->ready = xSemaphoreCreateCounting(1, 0);
    if (!(*out)->lock || !(*out)->ready) {
        agent_host_mailbox_delete(*out);
        *out = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void agent_host_mailbox_delete(agent_host_mailbox_handle_t h)
{
    if (!h) {
        return;
    }
    for (size_t i = 0; i < CLI_EVENT_LIMIT; ++i) {
        agent_host_mailbox_event_free(&h->items[i].event);
    }
    if (h->lock) {
        vSemaphoreDelete(h->lock);
    }
    if (h->ready) {
        vSemaphoreDelete(h->ready);
    }
    free(h);
}

bool agent_host_mailbox_owns(agent_host_mailbox_handle_t h, uint32_t id)
{
    if (!h || !id) {
        return false;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    bool owned = find(h, id) != NULL;
    xSemaphoreGive(h->lock);
    return owned;
}

esp_err_t agent_host_mailbox_track(agent_host_mailbox_handle_t h, uint32_t id)
{
    if (!h || !id) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    session_t *session = find(h, id);
    if (!session) {
        session = find(h, 0);
        if (session) {
            session->id = id;
            session->closed = true;
        }
    }
    xSemaphoreGive(h->lock);
    return session ? ESP_OK : ESP_ERR_NO_MEM;
}

void agent_host_mailbox_forget(agent_host_mailbox_handle_t h, uint32_t id)
{
    if (!h || !id) {
        return;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    session_t *session = find(h, id);
    if (session) {
        discard(h, id);
        memset(session, 0, sizeof(*session));
    }
    xSemaphoreGive(h->lock);
}

esp_err_t agent_host_mailbox_prepare_open(agent_host_mailbox_handle_t h, uint32_t id)
{
    if (!h || !id) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    session_t *session = find(h, id);
    esp_err_t err = !session ? ESP_ERR_NOT_FOUND : !session->closed ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        discard(h, id);
        session->closed = false;
        session->error = ESP_OK;
    }
    xSemaphoreGive(h->lock);
    return err;
}

void agent_host_mailbox_open_failed(agent_host_mailbox_handle_t h, uint32_t id)
{
    if (!h || !id) {
        return;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    session_t *session = find(h, id);
    if (session) {
        session->closed = true;
    }
    xSemaphoreGive(h->lock);
}

static esp_err_t copy_text(const agent_host_event_t *view, agent_host_mailbox_event_t *out, size_t available,
                           size_t *bytes)
{
    const claw_agent_event_t *raw = view->event;
    const char *text = NULL;
    switch (raw->kind) {
    case CLAW_AGENT_EVENT_KIND_OUTPUT_END:
        text = view->text;
        break;
    case CLAW_AGENT_EVENT_KIND_TOOL_RESULT:
        text = raw->data.tool_result.call.name;
        break;
    case CLAW_AGENT_EVENT_KIND_ERROR:
        text = raw->data.error.message;
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED: {
        const claw_agent_input_requested_event_t *r = &raw->data.input_requested;
        const char *name = r->tool_call.name ? r->tool_call.name : "unknown";
        const char *args = r->tool_call.arguments_json ? r->tool_call.arguments_json : "{}";
        const char *reason = r->reason ? r->reason : "";
        size_t a = strnlen(name, CLI_EVENT_BYTES + 1), b = strnlen(args, CLI_EVENT_BYTES + 1),
               c = strnlen(reason, CLI_EVENT_BYTES + 1);
        if (a + b + c > CLI_EVENT_BYTES) {
            return ESP_ERR_INVALID_SIZE;
        }
        int size = snprintf(NULL, 0, "Tool: %s\nArguments: %s\nReason: %s", name, args, reason);
        if (size < 0 || (size_t)size + 1 > available) {
            return ESP_ERR_INVALID_SIZE;
        }
        *bytes = (size_t)size + 1;
        out->text = malloc(*bytes);
        if (!out->text) {
            return ESP_ERR_NO_MEM;
        }
        snprintf(out->text, *bytes, "Tool: %s\nArguments: %s\nReason: %s", name, args, reason);
        return ESP_OK;
    }
    default:
        break;
    }
    if (!text) {
        return ESP_OK;
    }
    size_t size = strnlen(text, CLI_EVENT_BYTES + 1);
    if (size >= available) {
        return ESP_ERR_INVALID_SIZE;
    }
    *bytes = size + 1;
    out->text = malloc(*bytes);
    if (!out->text) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(out->text, text, *bytes);
    return ESP_OK;
}

bool agent_host_mailbox_observe(agent_host_mailbox_handle_t h, const agent_host_event_t *view, esp_err_t *error)
{
    if (error) {
        *error = ESP_OK;
    }
    if (!h || !view || !view->session_id) {
        return false;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    session_t *session = find(h, view->session_id);
    if (!session) {
        xSemaphoreGive(h->lock);
        return false;
    }
    if (view->kind != AGENT_HOST_STREAM) {
        xSemaphoreGive(h->lock);
        return true;
    }
    const claw_agent_event_t *raw = view->event;
    if (!raw) {
        xSemaphoreGive(h->lock);
        if (error) {
            *error = ESP_ERR_INVALID_ARG;
        }
        return true;
    }
    if (raw->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
        session->closed = true;
    }
    bool copy = raw->kind == CLAW_AGENT_EVENT_KIND_TURN_STARTED || raw->kind == CLAW_AGENT_EVENT_KIND_TURN_ENDED ||
                raw->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END || raw->kind == CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED ||
                raw->kind == CLAW_AGENT_EVENT_KIND_ERROR || raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_RESULT;
    if (copy && session->error == ESP_OK) {
        item_t *item = NULL;
        for (size_t i = 0; i < CLI_EVENT_LIMIT; ++i) {
            if (!h->items[i].sequence) {
                item = &h->items[i];
                break;
            }
        }
        if (!item || h->next_sequence == UINT64_MAX) {
            session->error = ESP_ERR_NO_MEM;
        } else {
            item->event.kind = raw->kind;
            item->event.session_id = view->session_id;
            item->event.turn_id = view->turn_id;
            if (raw->kind == CLAW_AGENT_EVENT_KIND_TURN_STARTED) {
                item->event.turn_id = raw->data.turn_started.turn_id;
                item->event.origin = raw->data.turn_started.origin;
            }
            if (raw->kind == CLAW_AGENT_EVENT_KIND_TURN_ENDED) {
                item->event.turn_id = raw->data.turn_ended.turn_id;
            }
            if (raw->kind == CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED) {
                item->event.request_id = raw->data.input_requested.request_id;
            }
            session->error = copy_text(view, &item->event, CLI_EVENT_BYTES - h->bytes, &item->bytes);
            if (session->error == ESP_OK) {
                item->sequence = ++h->next_sequence;
                h->bytes += item->bytes;
            } else {
                agent_host_mailbox_event_free(&item->event);
                memset(item, 0, sizeof(*item));
            }
        }
    }
    if (error) {
        *error = session->error;
    }
    xSemaphoreGive(h->lock);
    xSemaphoreGive(h->ready);
    return true;
}

static esp_err_t wait_event(agent_host_mailbox_handle_t h, uint32_t id, uint32_t timeout_ms, agent_host_mailbox_event_t *out)
{
    if (!h || !id) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        xSemaphoreTake(h->lock, portMAX_DELAY);
        session_t *session = find(h, id);
        esp_err_t err = ESP_ERR_TIMEOUT;
        if (!session) {
            err = ESP_ERR_NOT_FOUND;
        } else if (!out && session->closed) {
            discard(h, id);
            err = ESP_OK;
        } else if (out && session->error != ESP_OK) {
            err = session->error;
            discard(h, id);
        } else if (out) {
            item_t *first = NULL;
            for (size_t i = 0; i < CLI_EVENT_LIMIT; ++i) {
                item_t *item = &h->items[i];
                if (item->sequence && item->event.session_id == id && (!first || item->sequence < first->sequence)) {
                    first = item;
                }
            }
            if (first) {
                *out = first->event;
                h->bytes -= first->bytes;
                memset(first, 0, sizeof(*first));
                err = ESP_OK;
            } else if (session->closed) {
                out->kind = CLAW_AGENT_EVENT_KIND_CLOSED;
                out->session_id = id;
                err = ESP_OK;
            }
        }
        xSemaphoreGive(h->lock);
        if (err != ESP_ERR_TIMEOUT) {
            return err;
        }
        int64_t remaining = deadline - esp_timer_get_time();
        if (remaining <= 0) {
            return ESP_ERR_TIMEOUT;
        }
        TickType_t wait = pdMS_TO_TICKS((remaining + 999) / 1000);
        if (!wait) {
            wait = 1;
        }
        xSemaphoreTake(h->ready, wait);
    }
}

esp_err_t agent_host_mailbox_receive(agent_host_mailbox_handle_t h, uint32_t id, uint32_t timeout_ms, agent_host_mailbox_event_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    return wait_event(h, id, timeout_ms, out);
}

esp_err_t agent_host_mailbox_wait_closed(agent_host_mailbox_handle_t h, uint32_t id, uint32_t timeout_ms)
{
    return wait_event(h, id, timeout_ms, NULL);
}
