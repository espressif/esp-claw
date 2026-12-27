/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "router_internal.h"
#include "claw_event_json.h"
#include "claw_json.h"
#include "claw_task.h"
#include "claw_utils_time.h"
#include "esp_random.h"
#include "esp_timer.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROUTER_NATIVE_INGRESS_PRINCIPAL "native-event-ingress"
#define ROUTER_TRIGGER_CONTENT_TYPE "trigger"

static _Thread_local claw_event_router_handle_t callback_router;
void router_lock(claw_event_router_handle_t h)
{
    xSemaphoreTake(h->mutex, portMAX_DELAY);
}

void router_unlock(claw_event_router_handle_t h)
{
    xSemaphoreGive(h->mutex);
}

static bool context_valid(const claw_execution_context_t *ctx)
{
    return ctx && ctx->source >= CLAW_EXECUTION_MODEL && ctx->source <= CLAW_EXECUTION_MCP && ctx->principal &&
           ctx->principal[0] && strnlen(ctx->principal, 128) < 128 && ctx->deadline_us >= 0;
}

static bool owned(const router_event_t *packet, const claw_execution_context_t *ctx)
{
    return (ctx->source != CLAW_EXECUTION_MODEL && ctx->source != CLAW_EXECUTION_MCP) ||
           (ctx->source == packet->context.source && ctx->session_id == packet->context.session_id &&
            !strcmp(ctx->principal, packet->context.principal));
}

static void free_packet(router_event_t *packet)
{
    if (!packet) {
        return;
    }
    claw_event_free(&packet->event);
    free((void *)packet->context.principal);
    free((void *)packet->context.tool_call_id);
    free((void *)packet->context.channel);
    free((void *)packet->context.chat_id);
    free((void *)packet->context.correlation_id);
    free((void *)packet->context.event_lane);
    free(packet->resume);
    free(packet);
}

static esp_err_t copy_string(const char *input, const char **out, size_t max)
{
    *out = NULL;
    if (!input) {
        return ESP_OK;
    }
    size_t n = strnlen(input, max + 1);
    if (n > max || !claw_json_utf8_valid(input, n)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = strdup(input);
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t event_size(const claw_event_t *event, const claw_execution_context_t *ctx, size_t *bytes)
{
    *bytes = sizeof(router_event_t) + sizeof(router_execution_t);
    const char *strings[] = {event->text, event->payload_json, ctx->principal, ctx->tool_call_id,
                             ctx->channel, ctx->chat_id, ctx->correlation_id, ctx->event_lane
                            };
    static const size_t limits[] = {CLAW_EVENT_MAX_TEXT_BYTES, CLAW_EVENT_MAX_PAYLOAD_BYTES, 127, 1024, 15, 95, 95, 95};
    for (size_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
        if (!strings[i]) {
            continue;
        }
        size_t n = strnlen(strings[i], limits[i] + 1);
        if (n > limits[i]) {
            return ESP_ERR_INVALID_SIZE;
        }
        *bytes += n + 1;
    }
    return ESP_OK;
}

esp_err_t router_publish(claw_event_router_handle_t h, const claw_event_t *event, const claw_execution_context_t *ctx,
                         unsigned hops, bool native_ingress)
{
    if (!h || !event || !context_valid(ctx)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (hops > ROUTER_MAX_HOPS) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t bytes;
    esp_err_t err = event_size(event, ctx, &bytes);
    if (err != ESP_OK) {
        return err;
    }
    router_lock(h);
    if (!h->started || h->stopping) {
        err = ESP_ERR_INVALID_STATE;
    } else if (h->admitted_count >= h->config.event_queue_len + h->config.max_active_events ||
               bytes > h->config.max_event_bytes - h->admitted_bytes) {
        err = CLAW_LUA_ERR_BUSY;
    } else {
        h->admitted_count++;
        h->admitted_bytes += bytes;
    }
    router_unlock(h);
    if (err != ESP_OK) {
        return err;
    }
    router_event_t *packet = calloc(1, sizeof(*packet));
    if (!packet) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    packet->resume = calloc(1, sizeof(*packet->resume));
    if (!packet->resume) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    packet->bytes = bytes;
    err = claw_event_clone(event, &packet->event);
    if (err != ESP_OK) {
        goto fail;
    }
    if (!event->source[0] || !event->event_type[0]) {
        err = ESP_ERR_INVALID_ARG;
        goto fail;
    }
    if (event->payload_json) {
        cJSON *payload =
            claw_json_parse_bounded(event->payload_json, strlen(event->payload_json), CLAW_EVENT_MAX_PAYLOAD_BYTES);
        bool valid = router_json_valid(payload);
        cJSON_Delete(payload);
        if (!valid) {
            err = ESP_ERR_INVALID_ARG;
            goto fail;
        }
    }
    packet->context = *ctx;
    // Editable rules retain the publisher identity, never its authority to approve operations.
    packet->context.approval_policy = CLAW_APPROVAL_DENY;
    // Clear borrowed pointers before any allocation so every failure can use free_packet.
    packet->context.principal = packet->context.tool_call_id = packet->context.channel = NULL;
    packet->context.chat_id = packet->context.correlation_id = packet->context.event_lane = NULL;
#define COPY(name, max)                                                                                                \
    do {                                                                                                               \
        err = copy_string(ctx->name, &packet->context.name, max);                                                      \
        if (err != ESP_OK)                                                                                             \
            goto fail;                                                                                                 \
    } while (0)
    COPY(principal, 127);
    COPY(tool_call_id, 1024);
    COPY(channel, 15);
    COPY(chat_id, 95);
    COPY(correlation_id, 95);
    COPY(event_lane, 95);
#undef COPY
    int64_t deadline = esp_timer_get_time() + (int64_t)h->config.event_timeout_ms * 1000;
    if (!packet->context.deadline_us || packet->context.deadline_us > deadline) {
        packet->context.deadline_us = deadline;
    }
    if (packet->context.deadline_us <= esp_timer_get_time()) {
        err = ESP_ERR_TIMEOUT;
        goto fail;
    }
    packet->hops = hops;
    packet->native_ingress = native_ingress;
    packet->context.event_hops = hops;
    if (!packet->event.event_id[0]) {
        snprintf(packet->event.event_id, sizeof(packet->event.event_id), "evt-%016" PRIx64 "-%08" PRIx32,
                 (uint64_t)esp_timer_get_time(), esp_random());
    }
    if (!packet->event.timestamp_ms) {
        packet->event.timestamp_ms = claw_utils_time_now_ms();
    }
    router_lock(h);
    if (!h->started || h->stopping) {
        err = ESP_ERR_INVALID_STATE;
    } else if (h->queued >= h->config.event_queue_len) {
        err = CLAW_LUA_ERR_BUSY;
    } else {
        // Active and queued IDs are unique, making cancellation unambiguous.
        for (size_t i = 0; i < h->config.max_active_events; i++) {
            if (h->execution[i].packet && !strcmp(h->execution[i].packet->event.event_id, packet->event.event_id)) {
                err = ESP_ERR_INVALID_STATE;
            }
        }
        for (router_event_t *p = h->head; p && err == ESP_OK; p = p->next) {
            if (!strcmp(p->event.event_id, packet->event.event_id)) {
                err = ESP_ERR_INVALID_STATE;
            }
        }
        for (router_event_t *p = h->result_head; p && err == ESP_OK; p = p->next) {
            if (!strcmp(p->event.event_id, packet->event.event_id)) {
                err = ESP_ERR_INVALID_STATE;
            }
        }
        if (h->callback_packet && !strcmp(h->callback_packet->event.event_id, packet->event.event_id)) {
            err = ESP_ERR_INVALID_STATE;
        }
        for (size_t i = 0; i < h->config.result_history_len && err == ESP_OK; i++) {
            if (!strcmp(h->receipts[i].result.event_id, packet->event.event_id)) {
                err = ESP_ERR_INVALID_STATE;
            }
        }
        if (err == ESP_OK) {
            if (h->tail) {
                h->tail->next = packet;
            } else {
                h->head = packet;
            }
            h->tail = packet;
            ++h->queued;
            // Signal while protected: stop/delete cannot race a late signal.
            xSemaphoreGive(h->wake);
        }
    }
    router_unlock(h);
    if (err == ESP_OK) {
        return ESP_OK;
    }
fail:
    free_packet(packet);
    router_lock(h);
    h->admitted_count--;
    h->admitted_bytes -= bytes;
    xSemaphoreGive(h->wake);
    router_unlock(h);
    return err;
}

esp_err_t claw_event_router_publish(claw_event_router_handle_t h, const claw_event_t *event,
                                    const claw_execution_context_t *ctx)
{
    return router_publish(h, event, ctx, ctx ? ctx->event_hops : 0, false);
}

esp_err_t claw_event_router_publish_native(claw_event_router_handle_t h, const claw_event_t *event, const char *principal)
{
    if (!event) {
        return ESP_ERR_INVALID_ARG;
    }
    const claw_execution_context_t context = {
        .source = CLAW_EXECUTION_ROUTER,
        .principal = principal ? principal : ROUTER_NATIVE_INGRESS_PRINCIPAL,
        .session_id = event->session_id,
        .request_id = event->request_id,
        .channel = event->target_channel[0] ? event->target_channel : event->source_channel,
        .chat_id = event->target_endpoint[0] ? event->target_endpoint : event->chat_id,
        .correlation_id = event->correlation_id,
        .event_lane = event->message_id[0] ? event->message_id : event->source
    };
    return router_publish(h, event, &context, 0, true);
}

esp_err_t claw_event_router_publish_trigger(claw_event_router_handle_t h, const char *source, const char *type,
                                            const char *key, const char *payload_json)
{
    claw_event_t *event = calloc(1, sizeof(*event));
    if (!event) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (!source || !type || !key || strlen(source) >= sizeof(event->source) ||
            strlen(type) >= sizeof(event->event_type) || strlen(key) >= sizeof(event->message_id)) {
        goto done;
    }
    strcpy(event->source, source);
    strcpy(event->event_type, type);
    strcpy(event->message_id, key);
    strcpy(event->content_type, ROUTER_TRIGGER_CONTENT_TYPE);
    event->session_policy = CLAW_SESSION_POLICY_TRIGGER;
    event->payload_json = (char *)payload_json;
    err = claw_event_router_publish_native(h, event, NULL);
done:
    free(event);
    return err;
}

// Keys come only from the immutable host context, never the event payload.
static bool same_key(const router_event_t *a, const router_event_t *b)
{
    if (a->context.session_id || b->context.session_id) {
        return a->context.session_id && a->context.session_id == b->context.session_id;
    }
    bool a_chat = a->context.channel && a->context.channel[0] && a->context.chat_id && a->context.chat_id[0];
    bool b_chat = b->context.channel && b->context.channel[0] && b->context.chat_id && b->context.chat_id[0];
    if (a_chat || b_chat) {
        return a_chat && b_chat && !strcmp(a->context.channel, b->context.channel) &&
               !strcmp(a->context.chat_id, b->context.chat_id);
    }
    bool a_lane = a->context.event_lane && a->context.event_lane[0];
    bool b_lane = b->context.event_lane && b->context.event_lane[0];
    if (a_lane || b_lane) {
        return a_lane && b_lane && !strcmp(a->context.principal, b->context.principal) &&
               !strcmp(a->context.event_lane, b->context.event_lane);
    }
    return true; // Hosts may opt unkeyed triggers into an explicit trusted lane.
}

static router_event_t *take_ready(claw_event_router_handle_t h)
{
    router_event_t **link = &h->head, *previous = NULL;
    while (*link) {
        router_event_t *packet = *link;
        bool blocked = packet->parked && esp_timer_get_time() < packet->resume->retry_at_us;
        // A parked earlier event still owns its host ordering lane.
        for (router_event_t *earlier = h->head; earlier != packet; earlier = earlier->next) {
            if (same_key(earlier, packet)) {
                blocked = true;
            }
        }
        for (size_t i = 0; i < h->config.max_active_events; i++) {
            if (h->execution[i].packet && same_key(packet, h->execution[i].packet)) {
                blocked = true;
            }
        }
        // Terminal queued work owns no external operation. Retire it even when
        // its ordering key is occupied by a non-cooperative active action.
        if (!blocked || packet->cancelled || h->stopping ||
                esp_timer_get_time() >= packet->context.deadline_us) {
            *link = packet->next;
            if (h->tail == packet) {
                h->tail = previous;
            }
            packet->next = NULL;
            if (packet->parked) {
                --h->parked;
            } else {
                --h->queued;
            }
            return packet;
        }
        previous = packet;
        link = &packet->next;
    }
    return NULL;
}

// Called locked; expired/cancelled envelopes do not need an execution slot.
static router_event_t *take_terminal(claw_event_router_handle_t h, TickType_t *wait)
{
    router_event_t **link = &h->head, *previous = NULL;
    int64_t now = esp_timer_get_time();
    while (*link) {
        router_event_t *packet = *link;
        if (packet->cancelled || h->stopping || now >= packet->context.deadline_us) {
            *link = packet->next;
            if (h->tail == packet) {
                h->tail = previous;
            }
            packet->next = NULL;
            if (packet->parked) {
                --h->parked;
                packet->result = packet->resume->result;
            } else {
                --h->queued;
            }
            packet->result.last_error = packet->cancelled || h->stopping ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
            return packet;
        }
        int64_t deadline = packet->context.deadline_us;
        if (packet->parked && packet->resume->retry_at_us > now && packet->resume->retry_at_us < deadline) {
            deadline = packet->resume->retry_at_us;
        }
        uint32_t ms = deadline > now ? (uint32_t)((deadline - now + 999) / 1000) : 1;
        TickType_t ticks = pdMS_TO_TICKS(ms);
        if (!ticks) {
            ticks = 1;
        }
        if (ticks < *wait) {
            *wait = ticks;
        }
        previous = packet;
        link = &packet->next;
    }
    return NULL;
}

static void retire_packet(claw_event_router_handle_t h, router_event_t *packet)
{
    if (packet->parked) {
        router_execution_reset(packet->resume);
        packet->parked = false;
    }
    strcpy(packet->result.event_id, packet->event.event_id);
    packet->result.handled_at_ms = claw_utils_time_now_ms();
    router_lock(h);
    h->last = packet->result;
    router_receipt_t *receipt = &h->receipts[h->next_receipt];
    receipt->result = packet->result;
    receipt->source = packet->context.source;
    receipt->session_id = packet->context.session_id;
    strcpy(receipt->principal, packet->context.principal);
    h->next_receipt = (h->next_receipt + 1) % h->config.result_history_len;
    router_unlock(h);
    packet->next = NULL;
    router_lock(h);
    if (h->result_tail) {
        h->result_tail->next = packet;
    } else {
        h->result_head = packet;
    }
    h->result_tail = packet;
    xSemaphoreGive(h->result_wake);
    router_unlock(h);
}

// Callback I/O never occupies the coordinator. Envelopes keep admission charged
// through callback exit; the result queue cannot exceed the event budget.
static void result_worker(void *arg)
{
    claw_event_router_handle_t h = arg;
    for (;;) {
        router_lock(h);
        router_event_t *packet = h->result_head;
        if (packet) {
            h->callback_packet = packet;
            h->result_head = packet->next;
            if (!h->result_head) {
                h->result_tail = NULL;
            }
        }
        bool done = h->stopping && !atomic_load(&h->running) && !packet;
        router_unlock(h);
        if (done) {
            break;
        }
        if (!packet) {
            xSemaphoreTake(h->result_wake, portMAX_DELAY);
            continue;
        }
        if (h->config.on_result) {
            callback_router = h;
            h->config.on_result(&packet->event, &packet->result, &packet->context, h->config.user_ctx);
            callback_router = NULL;
        }
        size_t bytes = packet->bytes;
        router_lock(h);
        h->callback_packet = NULL;
        router_unlock(h);
        free_packet(packet);
        router_lock(h);
        --h->admitted_count;
        h->admitted_bytes -= bytes;
        xSemaphoreGive(h->wake);
        router_unlock(h);
    }
    atomic_store(&h->results_running, false);
    claw_task_delete(NULL);
}

static void worker(void *arg)
{
    claw_event_router_handle_t h = arg;
    for (;;) {
        bool progress = false, active = false;
        TickType_t wait = portMAX_DELAY;
        for (;;) {
            router_lock(h);
            router_event_t *terminal = take_terminal(h, &wait);
            router_unlock(h);
            if (!terminal) {
                break;
            }
            retire_packet(h, terminal);
            progress = true;
        }
        for (size_t i = 0; i < h->config.max_active_events; i++) {
            router_execution_t *execution = &h->execution[i];
            router_lock(h);
            bool starting = false;
            if (!execution->packet) {
                router_event_t *packet = take_ready(h);
                if (packet) {
                    if (packet->parked) {
                        *execution = *packet->resume;
                        packet->parked = false;
                    } else {
                        memset(execution, 0, sizeof(*execution));
                        execution->owner = h;
                        execution->packet = packet;
                        starting = true;
                    }
                }
            }
            router_event_t *packet = execution->packet;
            router_unlock(h);
            if (!packet) {
                continue;
            }
            active = true;
            if (starting) {
                router_execution_start(execution);
            }
            router_execution_state_t state = router_execution_step(execution);
            if (state == ROUTER_EXEC_WAITING) {
                if (execution->retrying && !execution->waiting) {
                    // NOT_FINISHED transferred no callback. It is safe to move
                    // this state out of the reserved execution slot until retry.
                    *packet->resume = *execution;
                    router_lock(h);
                    execution->packet = NULL;
                    packet->parked = true;
                    packet->next = h->head;
                    h->head = packet;
                    if (!h->tail) {
                        h->tail = packet;
                    }
                    ++h->parked;
                    router_unlock(h);
                    progress = true;
                    continue;
                }
                TickType_t deadline = router_execution_wait_ticks(execution);
                if (deadline < wait) {
                    wait = deadline;
                }
                continue;
            }
            progress = true;
            if (state == ROUTER_EXEC_READY) {
                continue;
            }
            packet->result = execution->result;
            router_execution_reset(execution);
            router_lock(h);
            execution->packet = NULL;
            router_unlock(h);
            retire_packet(h, packet);
        }
        router_lock(h);
        bool done = h->stopping && !active && !h->admitted_count;
        router_unlock(h);
        if (done) {
            break;
        }
        if (!progress) {
            xSemaphoreTake(h->wake, wait);
        }
    }
    router_lock(h);
    atomic_store(&h->running, false);
    xSemaphoreGive(h->result_wake);
    router_unlock(h);
    claw_task_delete(NULL);
}

esp_err_t claw_event_router_create(const claw_event_router_config_t *config, claw_event_router_handle_t *out)
{
    if (!config || !out || !config->runtime || !config->rules_path || !config->rules_path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_event_router_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->config = *config;
    const claw_event_router_config_t *c = &h->config;
    if (!c->result_history_len || c->result_history_len > 128 || !c->max_rules || c->max_rules > 128 ||
            !c->max_actions_per_rule || c->max_actions_per_rule > 16 || !c->max_document_bytes || c->max_document_bytes > 256 * 1024 ||
            c->max_rule_snapshots < 2 || c->max_rule_snapshots > 32 || !c->max_snapshot_bytes || c->max_snapshot_bytes > 32 * 1024 * 1024 ||
            !c->max_active_events || c->max_active_events > 16 || !c->max_event_bytes || c->max_event_bytes > 16 * 1024 * 1024 ||
            !c->event_queue_len || c->event_queue_len > 64 || !c->script_timeout_ms || c->script_timeout_ms > 30000 ||
            !c->event_timeout_ms || c->event_timeout_ms > 120000 || c->task_stack_bytes < 8192 || c->task_stack_bytes > 64 * 1024) {
        free(h);
        return ESP_ERR_INVALID_ARG;
    }
    h->receipts = calloc(h->config.result_history_len, sizeof(*h->receipts));
    h->execution = calloc(h->config.max_active_events, sizeof(*h->execution));
    h->revision = (uint64_t)esp_random() << 32;
    h->rules_path = strdup(config->rules_path);
    h->recovery_path = config->recovery_rules_path ? strdup(config->recovery_rules_path) : NULL;
    h->config.rules_path = h->rules_path;
    h->config.recovery_rules_path = h->recovery_path;
    h->mutex = xSemaphoreCreateMutex();
    h->edits = xSemaphoreCreateMutex();
    h->lifecycle = xSemaphoreCreateMutex();
    h->wake = xSemaphoreCreateCounting(1, 0);
    h->result_wake = xSemaphoreCreateCounting(1, 0);
    atomic_init(&h->results_running, false);
    atomic_init(&h->running, false);
    esp_err_t err = ESP_ERR_NO_MEM;
    if (!h->receipts || !h->execution || !h->rules_path || (config->recovery_rules_path && !h->recovery_path) || !h->mutex || !h->edits ||
            !h->lifecycle || !h->wake || !h->result_wake) {
        goto fail;
    }
    err = router_rules_load(h, true);
    if (err != ESP_OK) {
        goto fail;
    }
    *out = h;
    return ESP_OK;
fail:
    router_rules_release(h->rules);
    if (h->mutex) {
        vSemaphoreDelete(h->mutex);
    }
    if (h->edits) {
        vSemaphoreDelete(h->edits);
    }
    if (h->lifecycle) {
        vSemaphoreDelete(h->lifecycle);
    }
    if (h->wake) {
        vSemaphoreDelete(h->wake);
    }
    if (h->result_wake) {
        vSemaphoreDelete(h->result_wake);
    }
    free(h->receipts);
    free(h->execution);
    free(h->rules_path);
    free(h->recovery_path);
    free(h);
    return err;
}

esp_err_t claw_event_router_start(claw_event_router_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(h->lifecycle, portMAX_DELAY);
    router_lock(h);
    esp_err_t err = ESP_OK;
    if (h->stopping) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!h->started) {
        const claw_task_config_t task = {.name = "event_router",
                                         .stack_size = h->config.task_stack_bytes,
                                         .priority = 3,
                                         .core_id = tskNO_AFFINITY,
                                         .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                                        };
        atomic_store(&h->running, true);
        if (claw_task_create(&task, worker, h, NULL) != pdPASS) {
            atomic_store(&h->running, false);
            err = ESP_ERR_NO_MEM;
        } else {
            h->started = true;
            atomic_store(&h->results_running, true);
            if (claw_task_create(&task, result_worker, h, NULL) != pdPASS) {
                atomic_store(&h->results_running, false);
                h->stopping = true;
                xSemaphoreGive(h->wake);
                err = ESP_ERR_NO_MEM;
            }
        }
    }
    router_unlock(h);
    xSemaphoreGive(h->lifecycle);
    return err;
}

esp_err_t claw_event_router_stop(claw_event_router_handle_t h, uint32_t wait_ms)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (callback_router == h) {
        return ESP_ERR_INVALID_STATE;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    if (!xSemaphoreTake(h->lifecycle, pdMS_TO_TICKS(wait_ms))) {
        return ESP_ERR_TIMEOUT;
    }
    router_lock(h);
    h->stopping = true;
    xSemaphoreGive(h->wake);
    router_unlock(h);
    // A caller-owned file transaction admitted before stop must finish; no
    // task/VM holding edits may be destroyed while .tmp/.bak is in flight.
    int64_t remaining = deadline - esp_timer_get_time();
    TickType_t ticks = remaining > 0 ? pdMS_TO_TICKS((uint32_t)((remaining + 999) / 1000)) : 0;
    if (!xSemaphoreTake(h->edits, ticks)) {
        xSemaphoreGive(h->lifecycle);
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreGive(h->edits);
    while ((atomic_load(&h->running) || atomic_load(&h->results_running)) && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    esp_err_t err = atomic_load(&h->running) || atomic_load(&h->results_running) ? ESP_ERR_TIMEOUT : ESP_OK;
    xSemaphoreGive(h->lifecycle);
    return err;
}

esp_err_t claw_event_router_delete(claw_event_router_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    if (callback_router == h || atomic_load(&h->running) || atomic_load(&h->results_running) || (h->started && !h->stopping)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!xSemaphoreTake(h->edits, 0)) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreGive(h->edits);
    router_rules_release(h->rules);
    vSemaphoreDelete(h->mutex);
    vSemaphoreDelete(h->edits);
    vSemaphoreDelete(h->lifecycle);
    vSemaphoreDelete(h->wake);
    vSemaphoreDelete(h->result_wake);
    free(h->receipts);
    free(h->execution);
    free(h->rules_path);
    free(h->recovery_path);
    free(h);
    return ESP_OK;
}

esp_err_t claw_event_router_cancel_event(claw_event_router_handle_t h, const char *id,
                                         const claw_execution_context_t *ctx)
{
    if (!h || !id || !id[0] || !context_valid(ctx)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NOT_FOUND;
    router_lock(h);
    router_event_t *p;
    for (size_t i = 0; i < h->config.max_active_events; i++) {
        p = h->execution[i].packet;
        if (p && !strcmp(p->event.event_id, id) && owned(p, ctx)) {
            p->cancelled = true;
            err = ESP_OK;
        }
    }
    for (p = h->head; p; p = p->next) {
        if (!strcmp(p->event.event_id, id) && owned(p, ctx)) {
            p->cancelled = true;
            err = ESP_OK;
        }
    }
    xSemaphoreGive(h->wake);
    router_unlock(h);
    return err;
}

esp_err_t claw_event_router_purge_queue(claw_event_router_handle_t h, const char *type, const char *source,
                                        const claw_execution_context_t *ctx, size_t *cancelled)
{
    if (!h || !context_valid(ctx) || !cancelled) {
        return ESP_ERR_INVALID_ARG;
    }
    *cancelled = 0;
    router_lock(h);
    for (router_event_t *p = h->head; p; p = p->next) {
        if (!p->cancelled && (!type || !type[0] || !strcmp(type, p->event.event_type)) &&
                (!source || !source[0] || !strcmp(source, p->event.source)) && owned(p, ctx)) {
            p->cancelled = true;
            ++*cancelled;
        }
    }
    xSemaphoreGive(h->wake);
    router_unlock(h);
    return ESP_OK;
}

esp_err_t claw_event_router_get_last_result(claw_event_router_handle_t h, claw_event_router_result_t *out)
{
    if (!h || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    router_lock(h);
    *out = h->last;
    router_unlock(h);
    return ESP_OK;
}

esp_err_t claw_event_router_get_stats(claw_event_router_handle_t h, claw_event_router_stats_t *out)
{
    if (!h || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    router_lock(h);
    *out = (claw_event_router_stats_t) {
        .queued = h->queued, .parked = h->parked, .admitted_count = h->admitted_count,
        .admitted_bytes = h->admitted_bytes, .snapshots = h->snapshot_count,
        .snapshot_bytes = h->snapshot_bytes, .revision = h->revision
    };
    for (size_t i = 0; i < h->config.max_active_events; i++) {
        out->active += h->execution[i].packet != NULL;
    }
    router_unlock(h);
    return ESP_OK;
}

esp_err_t claw_event_router_get_event_result(claw_event_router_handle_t h, const char *id,
                                             const claw_execution_context_t *ctx, claw_event_router_result_t *out)
{
    if (!h || !id || !id[0] || !out || !context_valid(ctx)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NOT_FOUND;
    router_lock(h);
    for (size_t i = 0; i < h->config.result_history_len; i++) {
        router_receipt_t *r = &h->receipts[i];
        bool allowed = (ctx->source != CLAW_EXECUTION_MODEL && ctx->source != CLAW_EXECUTION_MCP) ||
                       (ctx->source == r->source && ctx->session_id == r->session_id &&
                        !strcmp(ctx->principal, r->principal));
        if (allowed && !strcmp(r->result.event_id, id)) {
            *out = r->result;
            err = ESP_OK;
            break;
        }
    }
    router_event_t *callback = h->callback_packet;
    if (err == ESP_ERR_NOT_FOUND && callback && !strcmp(callback->event.event_id, id) && owned(callback, ctx)) {
        *out = callback->result;
        err = ESP_OK;
    }
    for (router_event_t *p = h->result_head; p && err == ESP_ERR_NOT_FOUND; p = p->next) {
        if (!strcmp(p->event.event_id, id) && owned(p, ctx)) {
            *out = p->result;
            err = ESP_OK;
        }
    }
    for (router_event_t *p = h->head; p && err == ESP_ERR_NOT_FOUND; p = p->next) {
        if (!strcmp(p->event.event_id, id) && owned(p, ctx)) {
            err = ESP_ERR_NOT_FINISHED;
        }
    }
    for (size_t i = 0; i < h->config.max_active_events && err == ESP_ERR_NOT_FOUND; i++) {
        router_event_t *p = h->execution[i].packet;
        if (p && !strcmp(p->event.event_id, id) && owned(p, ctx)) {
            err = ESP_ERR_NOT_FINISHED;
        }
    }
    router_unlock(h);
    return err;
}
