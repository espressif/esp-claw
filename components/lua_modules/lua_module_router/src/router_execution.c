/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// The router task advances this state machine; service callbacks only wake it.
#include "router_internal.h"
#include "claw_event_json.h"
#include "esp_timer.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const claw_execution_context_t control_context = {
    .source = CLAW_EXECUTION_ROUTER, .principal = "router-control"
};

static esp_err_t interrupted(router_execution_t *execution)
{
    claw_event_router_handle_t h = execution->owner;
    router_lock(h);
    bool cancelled = h->stopping || execution->packet->cancelled;
    router_unlock(h);
    return cancelled ? ESP_ERR_INVALID_STATE
           : esp_timer_get_time() >= execution->packet->context.deadline_us ? ESP_ERR_TIMEOUT : ESP_OK;
}

static void script_complete(const char *id, claw_lua_job_status_t status, void *ctx)
{
    (void)id;
    router_execution_t *execution = ctx;
    claw_event_router_handle_t h = execution->owner;
    router_lock(h);
    execution->completion_error = status == CLAW_LUA_JOB_DONE ? ESP_OK
                                  : status == CLAW_LUA_JOB_TIMEOUT ? ESP_ERR_TIMEOUT : ESP_FAIL;
    execution->completed = true;
    // Wake under the same lock: the coordinator cannot retire this action and
    // stop/delete the owner before the callback has finished touching it.
    xSemaphoreGive(h->wake);
    router_unlock(h);
}

static esp_err_t begin_script(router_execution_t *execution, const cJSON *input)
{
    claw_event_router_handle_t h = execution->owner;
    const cJSON *args = cJSON_GetObjectItemCaseSensitive(input, "args");
    const cJSON *path = cJSON_GetObjectItemCaseSensitive(input, "path");
    if (!cJSON_IsString(path) || !path->valuestring[0] || strlen(path->valuestring) >= ROUTER_PATH_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    char *json = args ? cJSON_PrintUnformatted(args) : strdup("{}");
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    if (strlen(json) > ROUTER_MAX_ARGS_BYTES) {
        free(json);
        return ESP_ERR_INVALID_SIZE;
    }
    router_lock(h);
    execution->completed = false;
    execution->cancel_sent = false;
    execution->waiting = true;
    router_unlock(h);
    const cJSON *timeout = cJSON_GetObjectItemCaseSensitive(input, "timeout_ms");
    claw_lua_request_t request = {.path = path->valuestring,
                                  .args_json = json,
                                  .timeout_set = true,
                                  .timeout_ms = timeout ? (uint32_t)timeout->valueint : h->config.script_timeout_ms,
                                  .on_complete = script_complete,
                                  .completion_ctx = execution
                                 };
    execution->native_context = execution->packet->context;
    execution->native_context.event_hops = execution->packet->hops + 1;
    esp_err_t err = claw_lua_runtime_submit(h->config.runtime, &request, &execution->native_context, execution->job);
    free(json);
    // Rejection never transfers callback ownership. A successful submit may
    // already have completed; do not clear its completion record here.
    if (err != ESP_OK) {
        execution->waiting = false;
    }
    return err;
}

static bool native_stopped(void *ctx)
{
    router_execution_t *execution = ctx;
    claw_event_router_handle_t h = execution->owner;
    router_lock(h);
    bool stop = h->stopping || execution->packet->cancelled;
    router_unlock(h);
    return stop || esp_timer_get_time() >= execution->native_context.deadline_us;
}

static void native_complete(esp_err_t result, void *ctx)
{
    router_execution_t *execution = ctx;
    claw_event_router_handle_t h = execution->owner;
    router_lock(h);
    // Classify at actual completion, not when the coordinator next runs. A
    // backend may ignore cancellation and return success after its action cap.
    execution->completion_error = esp_timer_get_time() >= execution->native_context.deadline_us
                                  ? ESP_ERR_TIMEOUT : result;
    execution->completed = true;
    xSemaphoreGive(h->wake);
    router_unlock(h);
}

static bool input_id(const cJSON *input, const char *key, uint32_t *out)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(input, key);
    *out = 0;
    if (!value) {
        return true;
    }
    if (cJSON_IsNumber(value) && value->valuedouble >= 1 && value->valuedouble <= UINT32_MAX &&
            floor(value->valuedouble) == value->valuedouble) {
        *out = (uint32_t)value->valuedouble;
        return true;
    }
    if (!cJSON_IsString(value) || !value->valuestring[0]) {
        return false;
    }
    uint64_t number = 0;
    for (const char *p = value->valuestring; *p; ++p) {
        if (*p < '0' || *p > '9' || number > (UINT32_MAX - (uint32_t)(*p - '0')) / 10) {
            return false;
        }
        number = number * 10 + (uint32_t)(*p - '0');
    }
    *out = (uint32_t)number;
    return number != 0;
}

// The coordinator assigns FIFO tickets when a native action becomes ready.
// Host lanes order events; these leases order actual target resources.
static bool same_resource(const router_execution_t *a, const router_execution_t *b)
{
    if (!a->resource_kind || a->resource_kind != b->resource_kind) {
        return false;
    }
    if (a->resource_kind == ROUTER_RESOURCE_AGENT) {
        return a->resource_session == b->resource_session;
    }
    return !strcmp(a->resource_channel, b->resource_channel) && !strcmp(a->resource_chat, b->resource_chat);
}

static esp_err_t claim_resource(router_execution_t *e, const claw_event_router_input_t *input,
                                const claw_event_router_message_t *message)
{
    claw_event_router_handle_t h = e->owner;
    if (!e->resource_ticket) {
        if (input) {
            e->resource_session = input->session_id ? input->session_id : e->packet->context.session_id;
            e->resource_kind = e->resource_session ? ROUTER_RESOURCE_AGENT : ROUTER_RESOURCE_NONE;
        } else {
            const char *channel = message->channel && message->channel[0] ? message->channel : e->packet->context.channel;
            const char *chat = message->chat_id && message->chat_id[0] ? message->chat_id : e->packet->context.chat_id;
            if (channel && channel[0] && chat && chat[0]) {
                if (strlen(channel) >= sizeof(e->resource_channel) || strlen(chat) >= sizeof(e->resource_chat)) {
                    return ESP_ERR_INVALID_SIZE;
                }
                strcpy(e->resource_channel, channel);
                strcpy(e->resource_chat, chat);
                e->resource_kind = ROUTER_RESOURCE_IM;
            }
        }
        if (!e->resource_kind) {
            return ESP_OK;    // The injected adapter still validates missing targets.
        }
        if (h->next_resource_ticket == UINT64_MAX) {
            return ESP_ERR_INVALID_STATE;
        }
        e->resource_ticket = ++h->next_resource_ticket;
    }
    for (size_t i = 0; i < h->config.max_active_events; i++) {
        router_execution_t *other = &h->execution[i];
        if (other != e && other->packet && other->resource_ticket && same_resource(e, other) &&
                (other->resource_claimed || other->resource_ticket < e->resource_ticket)) {
            return ESP_ERR_NOT_FINISHED;
        }
    }
    router_lock(h);
    for (router_event_t *p = h->head; p; p = p->next) {
        router_execution_t *other = p->resume;
        if (p->parked && other->resource_ticket && same_resource(e, other) &&
                other->resource_ticket < e->resource_ticket) {
            router_unlock(h);
            return ESP_ERR_NOT_FINISHED;
        }
    }
    router_unlock(h);
    e->resource_claimed = true;
    return ESP_OK;
}

static esp_err_t dispatch_native(router_execution_t *execution, const claw_event_router_input_t *input,
                                 const claw_event_router_message_t *message)
{
    claw_event_router_handle_t h = execution->owner;
    bool agent = input != NULL;
    if ((agent && !h->config.agent_input) || (!agent && !h->config.im_send)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!execution->retrying) {
        execution->native_context = execution->packet->context;
        int64_t deadline = esp_timer_get_time() + (int64_t)h->config.script_timeout_ms * 1000;
        if (execution->native_context.deadline_us > deadline) {
            execution->native_context.deadline_us = deadline;
        }
    }
    const claw_event_router_action_context_t action = {
        .native_event = execution->packet->native_ingress ? &execution->packet->event : NULL,
        .execution = &execution->native_context, .stop_requested = native_stopped, .stop_ctx = execution,
        .complete = native_complete, .complete_ctx = execution
    };
    router_lock(h);
    execution->waiting = true;
    execution->completed = false;
    execution->cancel_sent = false;
    execution->native_action = true;
    router_unlock(h);
    esp_err_t err = claim_resource(execution, input, message);
    if (err == ESP_OK) {
        err = agent ? h->config.agent_input(h->config.action_ctx, input, &action)
              : h->config.im_send(h->config.action_ctx, message, &action);
    }
    if (err != ESP_OK) {
        execution->waiting = false;
        execution->resource_claimed = false;
    }
    return err;
}

static esp_err_t begin_native(router_execution_t *execution, const cJSON *input, bool agent)
{
    const cJSON *item;
    cJSON_ArrayForEach(item, input) {
        if (agent && (!strcmp(item->string, "session_id") || !strcmp(item->string, "request_id"))) {
            continue;
        }
        if (!cJSON_IsString(item)) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (agent) {
        claw_event_router_input_t request = {.text = router_string(input, "text")};
        if (!input_id(input, "session_id", &request.session_id) || !input_id(input, "request_id", &request.request_id)) {
            return ESP_ERR_INVALID_ARG;
        }
        return dispatch_native(execution, &request, NULL);
    }
    const claw_event_router_message_t message = {
        .channel = router_string(input, "channel"), .chat_id = router_string(input, "chat_id"),
        .message = router_string(input, "message"), .message_id = router_string(input, "message_id"),
        .event_type = router_string(input, "event_type"), .link_url = router_string(input, "link_url"),
        .link_label = router_string(input, "link_label")
    };
    return dispatch_native(execution, NULL, &message);
}

static esp_err_t direct_native(router_execution_t *execution, const cJSON *input, bool agent)
{
    static const char *const keys[] = {"channel", "chat_id", "message", "message_id", "event_type", "link_url", "link_label"};
    const char *values[7] = {0};
    char *owned[7] = {0};
    if (agent && (cJSON_GetObjectItemCaseSensitive(input, "session_id") ||
                  cJSON_GetObjectItemCaseSensitive(input, "request_id"))) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err = ESP_OK;
    size_t count = agent ? 1 : 7, bytes = 0;
    for (size_t i = 0; i < count && err == ESP_OK; i++) {
        err = router_scalar(execution->rules, cJSON_GetObjectItemCaseSensitive(input, agent ? "text" : keys[i]),
                            &execution->packet->event, &values[i], &owned[i]);
        if (err == ESP_OK) {
            bytes += strlen(values[i]);
            if (bytes > ROUTER_MAX_ARGS_BYTES) {
                err = ESP_ERR_INVALID_SIZE;
            }
        }
    }
    if (err == ESP_OK) {
        if (agent) {
            const claw_event_router_input_t request = {.text = values[0]};
            err = dispatch_native(execution, &request, NULL);
        } else {
            const claw_event_router_message_t message = {.channel = values[0], .chat_id = values[1],
                                                         .message = values[2], .message_id = values[3], .event_type = values[4],
                                                         .link_url = values[5], .link_label = values[6]
                                                        };
            err = dispatch_native(execution, NULL, &message);
        }
    }
    for (size_t i = 0; i < count; i++) {
        free(owned[i]);
    }
    return err;
}

static esp_err_t ensure_context(router_execution_t *execution)
{
    if (execution->context) {
        return ESP_OK;
    }
    execution->context = router_event_context(&execution->packet->event);
    return execution->context ? router_rule_context(execution->context, execution->rule, execution->remainder)
           : ESP_ERR_NO_MEM;
}

static esp_err_t send_app_command(router_execution_t *e, const cJSON *input)
{
    claw_event_router_handle_t h = e->owner;
    if (!e->packet->native_ingress) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (!h->config.app_command) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    bool reply = router_bool(input, "reply", false);
    if (reply && e->result.command_count >= CLAW_ROUTER_COMMAND_RECEIPTS) {
        return ESP_ERR_INVALID_SIZE;
    }
    const cJSON *payload = cJSON_GetObjectItemCaseSensitive(input, "payload");
    char *json = payload ? cJSON_PrintUnformatted(payload) : strdup("null");
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = h->config.app_command(h->config.action_ctx, &e->packet->context, router_string(e->rule, "id"),
                                          router_string(input, "app_id"), router_string(input, "command"), json,
                                          reply ? e->result.command_ids[e->result.command_count] : NULL);
    free(json);
    if (err == ESP_OK && reply) {
        e->result.command_count++;
    }
    return err;
}

static esp_err_t begin_action(router_execution_t *execution)
{
    claw_event_router_handle_t h = execution->owner;
    const cJSON *action = execution->action;
    const char *type = router_string(action, "type");
    execution->native_action = false;
    esp_err_t err;
    if (!strcmp(type, "im_send") || !strcmp(type, "agent_input")) {
        err = direct_native(execution, cJSON_GetObjectItemCaseSensitive(action, "input"), !strcmp(type, "agent_input"));
        if (err != ESP_ERR_NOT_SUPPORTED || execution->native_action) {
            return err;
        }
    }
    err = ensure_context(execution);
    if (err != ESP_OK) {
        return err;
    }
    cJSON *input = NULL;
    err = router_render(cJSON_GetObjectItemCaseSensitive(action, "input"), execution->context, &input);
    if (err != ESP_OK) {
        return err;
    }
    if (!strcmp(type, "run_script")) {
        err = begin_script(execution, input);
    } else if (!strcmp(type, "app_command")) {
        err = send_app_command(execution, input);
    } else if (!strcmp(type, "im_send") || !strcmp(type, "agent_input")) {
        err = begin_native(execution, input, !strcmp(type, "agent_input"));
    } else {
        claw_event_t *event = calloc(1, sizeof(*event));
        err = event ? claw_event_from_json(input, event) : ESP_ERR_NO_MEM;
        if (err == ESP_OK) {
            err = router_publish(h, event, &execution->packet->context, execution->packet->hops + 1,
                                 execution->packet->native_ingress);
        }
        if (event) {
            claw_event_free(event);
        }
        free(event);
    }
    cJSON_Delete(input);
    return err;
}

static esp_err_t render_ack(router_execution_t *execution)
{
    const cJSON *ack = cJSON_GetObjectItemCaseSensitive(execution->rule, "ack");
    if (!ack || execution->result.ack[0]) {
        return ESP_OK;
    }
    const char *value;
    char *owned = NULL;
    esp_err_t err = router_scalar(execution->rules, ack, &execution->packet->event, &value, &owned);
    if (err == ESP_OK) {
        err = strlen(value) < sizeof(execution->result.ack) ? ESP_OK : ESP_ERR_INVALID_SIZE;
        if (err == ESP_OK) {
            strcpy(execution->result.ack, value);
        }
    }
    free(owned);
    if (err != ESP_ERR_NOT_SUPPORTED) {
        return err;
    }
    err = ensure_context(execution);
    if (err != ESP_OK) {
        return err;
    }
    cJSON *rendered = NULL;
    err = router_render(ack, execution->context, &rendered);
    if (err == ESP_OK) {
        if (!cJSON_IsString(rendered) || strlen(rendered->valuestring) >= sizeof(execution->result.ack)) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            strcpy(execution->result.ack, rendered->valuestring);
        }
    }
    cJSON_Delete(rendered);
    return err;
}

void router_execution_start(router_execution_t *execution)
{
    claw_event_router_handle_t h = execution->owner;
    execution->rules = router_rules_acquire(h);
    execution->result.revision = execution->rules ? execution->rules->revision : 0;
    execution->result.last_error = interrupted(execution);
    if (execution->result.last_error == ESP_OK && !execution->rules) {
        execution->result.last_error = ESP_ERR_NO_MEM;
    }
    if (execution->rules) {
        execution->next_rule = execution->rules->root->child;
    }
}

static router_execution_state_t action_finished(router_execution_t *execution, esp_err_t err)
{
    execution->retrying = false;
    execution->resource_claimed = false;
    execution->resource_ticket = 0;
    execution->resource_kind = ROUTER_RESOURCE_NONE;
    if (err != ESP_OK) {
        ++execution->result.failed_actions;
        execution->result.last_error = err;
        if (!router_bool(execution->action, "fail_open", false)) {
            return ROUTER_EXEC_DONE;
        }
    }
    execution->action = execution->action->next;
    return ROUTER_EXEC_READY;
}

router_execution_state_t router_execution_step(router_execution_t *execution)
{
    claw_event_router_handle_t h = execution->owner;
    esp_err_t interrupted_error = interrupted(execution);
    if (execution->waiting) {
        router_lock(h);
        bool completed = execution->completed;
        esp_err_t err = execution->completion_error;
        router_unlock(h);
        if (!completed) {
            if (interrupted_error == ESP_OK && execution->native_action &&
                    esp_timer_get_time() >= execution->native_context.deadline_us) {
                interrupted_error = ESP_ERR_TIMEOUT;
            }
            if (interrupted_error != ESP_OK && !execution->cancel_sent) {
                execution->cancel_sent = true;
                if (!execution->native_action) {
                    (void)claw_lua_runtime_cancel(h->config.runtime, CLAW_LUA_JOB_BY_ID, execution->job, &control_context, NULL);
                }
            }
            return ROUTER_EXEC_WAITING;
        }
        execution->waiting = false;
        return action_finished(execution, interrupted_error != ESP_OK ? interrupted_error : err);
    }
    if (interrupted_error != ESP_OK) {
        execution->result.last_error = interrupted_error;
        return ROUTER_EXEC_DONE;
    }
    if (!execution->rules) {
        return ROUTER_EXEC_DONE;
    }
    if (execution->action) {
        if (execution->retrying) {
            int64_t now = esp_timer_get_time();
            if (now >= execution->native_context.deadline_us) {
                return action_finished(execution, ESP_ERR_TIMEOUT);
            }
            if (now < execution->retry_at_us) {
                return ROUTER_EXEC_WAITING;
            }
        } else {
            ++execution->result.action_count;
        }
        if (!strcmp(router_string(execution->action, "type"), "drop")) {
            execution->result.route = CLAW_EVENT_ROUTER_DROPPED;
            return ROUTER_EXEC_DONE;
        }
        esp_err_t err = begin_action(execution);
        if (execution->native_action && err == ESP_ERR_NOT_FINISHED) {
            // No callback or side effect was accepted. Retain this action and
            // its deadline; other routing keys may run during the backoff.
            execution->retrying = true;
            execution->retry_at_us = esp_timer_get_time() + (int64_t)ROUTER_POLL_MS * 1000;
            return ROUTER_EXEC_WAITING;
        }
        execution->retrying = false;
        return execution->waiting ? ROUTER_EXEC_WAITING : action_finished(execution, err);
    }
    if (execution->rule && router_bool(execution->rule, "consume_on_match", false)) {
        execution->result.route = CLAW_EVENT_ROUTER_CONSUMED;
        return ROUTER_EXEC_DONE;
    }
    const cJSON *rule = execution->next_rule;
    if (!rule) {
        return ROUTER_EXEC_DONE;
    }
    execution->next_rule = rule->next;
    const char *remainder = NULL;
    if (!router_rule_matches(rule, &execution->packet->event, &remainder)) {
        return ROUTER_EXEC_READY;
    }
    execution->rule = rule;
    if (!execution->result.matched_rules++) {
        strcpy(execution->result.first_rule_id, router_string(rule, "id"));
    }
    execution->result.route = CLAW_EVENT_ROUTER_PROCESSED;
    execution->remainder = remainder;
    cJSON_Delete(execution->context);
    execution->context = NULL;
    esp_err_t err = render_ack(execution);
    if (err != ESP_OK) {
        execution->result.last_error = err;
        return ROUTER_EXEC_DONE;
    }
    execution->action = cJSON_GetObjectItemCaseSensitive(rule, "actions")->child;
    return ROUTER_EXEC_READY;
}

TickType_t router_execution_wait_ticks(router_execution_t *execution)
{
    if (execution->cancel_sent) {
        return portMAX_DELAY;
    }
    int64_t deadline = execution->packet->context.deadline_us;
    if (execution->native_action && execution->native_context.deadline_us < deadline) {
        deadline = execution->native_context.deadline_us;
    }
    if (execution->retrying && execution->retry_at_us < deadline) {
        deadline = execution->retry_at_us;
    }
    int64_t remaining = deadline - esp_timer_get_time();
    if (remaining <= 0) {
        return 0;
    }
    TickType_t ticks = pdMS_TO_TICKS((uint32_t)((remaining + 999) / 1000));
    return ticks ? ticks : 1;
}

void router_execution_reset(router_execution_t *execution)
{
    router_rules_release(execution->rules);
    cJSON_Delete(execution->context);
    execution->rules = NULL;
    execution->context = NULL;
}
