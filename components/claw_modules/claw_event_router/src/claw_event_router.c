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

static _Thread_local claw_event_router_handle_t callback_router;
static const claw_execution_context_t control_context = {.source = CLAW_EXECUTION_ROUTER,
                                                         .principal = "router-control"};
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
    if (!packet)
        return;
    claw_event_free(&packet->event);
    free((void *)packet->context.principal);
    free((void *)packet->context.tool_call_id);
    free((void *)packet->context.channel);
    free((void *)packet->context.chat_id);
    free((void *)packet->context.correlation_id);
    free(packet);
}
static esp_err_t copy_string(const char *input, const char **out, size_t max)
{
    *out = NULL;
    if (!input)
        return ESP_OK;
    size_t n = strnlen(input, max + 1);
    if (n > max || !claw_json_utf8_valid(input, n))
        return ESP_ERR_INVALID_ARG;
    *out = strdup(input);
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}
static esp_err_t publish(claw_event_router_handle_t h, const claw_event_t *event, const claw_execution_context_t *ctx,
                         unsigned hops)
{
    if (!h || !event || !context_valid(ctx))
        return ESP_ERR_INVALID_ARG;
    if (hops > ROUTER_MAX_HOPS)
        return ESP_ERR_INVALID_SIZE;
    router_event_t *packet = calloc(1, sizeof(*packet));
    if (!packet)
        return ESP_ERR_NO_MEM;
    esp_err_t err = claw_event_clone(event, &packet->event);
    if (err != ESP_OK)
        goto fail;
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
    // Clear borrowed pointers before any allocation so every failure can use free_packet.
    packet->context.principal = packet->context.tool_call_id = packet->context.channel = NULL;
    packet->context.chat_id = packet->context.correlation_id = NULL;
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
#undef COPY
    int64_t deadline = esp_timer_get_time() + (int64_t)h->config.event_timeout_ms * 1000;
    if (!packet->context.deadline_us || packet->context.deadline_us > deadline)
        packet->context.deadline_us = deadline;
    if (packet->context.deadline_us <= esp_timer_get_time()) {
        err = ESP_ERR_TIMEOUT;
        goto fail;
    }
    packet->hops = hops;
    if (!packet->event.event_id[0])
        snprintf(packet->event.event_id, sizeof(packet->event.event_id), "evt-%016" PRIx64 "-%08" PRIx32,
                 (uint64_t)esp_timer_get_time(), esp_random());
    if (!packet->event.timestamp_ms)
        packet->event.timestamp_ms = claw_utils_time_now_ms();
    router_lock(h);
    if (!h->started || h->stopping)
        err = ESP_ERR_INVALID_STATE;
    else if (h->queued >= h->config.event_queue_len)
        err = CLAW_LUA_ERR_BUSY;
    else {
        // Active and queued IDs are unique, making cancellation unambiguous.
        if (h->active && !strcmp(h->active->event.event_id, packet->event.event_id))
            err = ESP_ERR_INVALID_STATE;
        for (router_event_t *p = h->head; p && err == ESP_OK; p = p->next)
            if (!strcmp(p->event.event_id, packet->event.event_id))
                err = ESP_ERR_INVALID_STATE;
        if (err == ESP_OK) {
            if (h->tail)
                h->tail->next = packet;
            else
                h->head = packet;
            h->tail = packet;
            ++h->queued;
            // Signal while protected: stop/delete cannot race a late signal.
            xSemaphoreGive(h->wake);
        }
    }
    router_unlock(h);
    if (err == ESP_OK)
        return ESP_OK;
fail:
    free_packet(packet);
    return err;
}
esp_err_t claw_event_router_publish(claw_event_router_handle_t h, const claw_event_t *event,
                                    const claw_execution_context_t *ctx)
{
    return publish(h, event, ctx, 0);
}

static esp_err_t interrupted(claw_event_router_handle_t h, router_event_t *packet)
{
    router_lock(h);
    bool cancelled = h->stopping || packet->cancelled;
    router_unlock(h);
    return cancelled                                             ? ESP_ERR_INVALID_STATE
           : esp_timer_get_time() >= packet->context.deadline_us ? ESP_ERR_TIMEOUT
                                                                 : ESP_OK;
}

typedef struct {
    atomic_uint refs;
    atomic_bool completed;
    claw_lua_job_status_t status;
    SemaphoreHandle_t wake;
} action_wait_t;
static void release_wait(action_wait_t *wait)
{
    if (atomic_fetch_sub(&wait->refs, 1) == 1) {
        vSemaphoreDelete(wait->wake);
        free(wait);
    }
}
static void script_complete(const char *id, claw_lua_job_status_t status, void *ctx)
{
    (void)id;
    action_wait_t *wait = ctx;
    wait->status = status;
    atomic_store(&wait->completed, true);
    xSemaphoreGive(wait->wake);
    release_wait(wait);
}
static esp_err_t run_script(claw_event_router_handle_t h, router_event_t *packet, const cJSON *input)
{
    const cJSON *args = cJSON_GetObjectItemCaseSensitive(input, "args");
    const cJSON *path = cJSON_GetObjectItemCaseSensitive(input, "path");
    if (!cJSON_IsString(path) || !path->valuestring[0] || strlen(path->valuestring) >= ROUTER_PATH_BYTES)
        return ESP_ERR_INVALID_ARG;
    char *json = args ? cJSON_PrintUnformatted(args) : strdup("{}");
    if (!json)
        return ESP_ERR_NO_MEM;
    if (strlen(json) > ROUTER_MAX_ARGS_BYTES) {
        free(json);
        return ESP_ERR_INVALID_SIZE;
    }
    action_wait_t *wait = calloc(1, sizeof(*wait));
    if (!wait) {
        free(json);
        return ESP_ERR_NO_MEM;
    }
    wait->wake = xSemaphoreCreateCounting(1, 0);
    if (!wait->wake) {
        free(json);
        free(wait);
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&wait->refs, 2);
    atomic_init(&wait->completed, false);
    const cJSON *timeout = cJSON_GetObjectItemCaseSensitive(input, "timeout_ms");
    claw_lua_request_t request = {.path = path->valuestring,
                                  .args_json = json,
                                  .timeout_set = true,
                                  .timeout_ms = timeout ? (uint32_t)timeout->valueint : h->config.script_timeout_ms,
                                  .on_complete = script_complete,
                                  .completion_ctx = wait};
    claw_lua_job_id_t id;
    esp_err_t err = claw_lua_runtime_submit(h->config.runtime, &request, &packet->context, id);
    free(json);
    if (err != ESP_OK) {
        release_wait(wait);
        release_wait(wait);
        return err;
    }
    router_lock(h);
    memcpy(h->active_job, id, sizeof(id));
    router_unlock(h);
    esp_err_t cancellation = ESP_OK;
    while (!atomic_load(&wait->completed)) {
        esp_err_t current = interrupted(h, packet);
        if (current != ESP_OK && cancellation == ESP_OK) {
            cancellation = current;
            (void)claw_lua_runtime_cancel(h->config.runtime, id, &control_context);
        }
        xSemaphoreTake(wait->wake, pdMS_TO_TICKS(ROUTER_POLL_MS));
    }
    router_lock(h);
    h->active_job[0] = 0;
    router_unlock(h);
    err = wait->status == CLAW_LUA_JOB_DONE      ? ESP_OK
          : wait->status == CLAW_LUA_JOB_TIMEOUT ? ESP_ERR_TIMEOUT
                                                 : ESP_FAIL;
    if (cancellation != ESP_OK)
        err = cancellation;
    release_wait(wait);
    return err;
}
static esp_err_t execute_action(claw_event_router_handle_t h, router_event_t *packet, const cJSON *action,
                                const cJSON *context)
{
    cJSON *input = NULL;
    esp_err_t err = router_render(cJSON_GetObjectItemCaseSensitive(action, "input"), context, &input);
    if (err != ESP_OK)
        return err;
    if (!strcmp(router_string(action, "type"), "run_script"))
        err = run_script(h, packet, input);
    else {
        claw_event_t *event = calloc(1, sizeof(*event));
        err = event ? claw_event_from_json(input, event) : ESP_ERR_NO_MEM;
        if (err == ESP_OK)
            err = publish(h, event, &packet->context, packet->hops + 1);
        if (event)
            claw_event_free(event);
        free(event);
    }
    cJSON_Delete(input);
    return err;
}
static esp_err_t render_ack(const cJSON *rule, const cJSON *context, claw_event_router_result_t *result)
{
    const cJSON *ack = cJSON_GetObjectItemCaseSensitive(rule, "ack");
    if (!ack || result->ack[0])
        return ESP_OK;
    cJSON *rendered = NULL;
    esp_err_t err = router_render(ack, context, &rendered);
    if (err == ESP_OK) {
        if (!cJSON_IsString(rendered) || strlen(rendered->valuestring) >= sizeof(result->ack))
            err = ESP_ERR_INVALID_SIZE;
        else
            strcpy(result->ack, rendered->valuestring);
    }
    cJSON_Delete(rendered);
    return err;
}
static void process_event(claw_event_router_handle_t h, router_event_t *packet, claw_event_router_result_t *result)
{
    router_rules_t *rules = router_rules_acquire(h);
    cJSON *context = router_event_context(&packet->event);
    esp_err_t err = interrupted(h, packet);
    if (err == ESP_OK && (!rules || !context))
        err = ESP_ERR_NO_MEM;
    if (err != ESP_OK) {
        result->last_error = err;
        goto done;
    }
    const cJSON *rule;
    cJSON_ArrayForEach(rule, rules->root)
    {
        const char *remainder = NULL;
        if (!router_rule_matches(rule, &packet->event, &remainder))
            continue;
        if (!result->matched_rules++)
            strcpy(result->first_rule_id, router_string(rule, "id"));
        result->route = CLAW_EVENT_ROUTER_PROCESSED;
        err = router_rule_context(context, rule, remainder);
        if (err == ESP_OK)
            err = render_ack(rule, context, result);
        if (err != ESP_OK) {
            result->last_error = err;
            goto done;
        }
        const cJSON *action;
        cJSON_ArrayForEach(action, cJSON_GetObjectItemCaseSensitive(rule, "actions"))
        {
            err = interrupted(h, packet);
            if (err == ESP_OK) {
                ++result->action_count;
                if (!strcmp(router_string(action, "type"), "drop")) {
                    result->route = CLAW_EVENT_ROUTER_DROPPED;
                    goto done;
                }
                err = execute_action(h, packet, action, context);
            }
            if (err != ESP_OK) {
                ++result->failed_actions;
                result->last_error = err;
                if (!router_bool(action, "fail_open", false))
                    goto done;
            }
        }
        if (router_bool(rule, "consume_on_match", false)) {
            result->route = CLAW_EVENT_ROUTER_CONSUMED;
            break;
        }
    }
done:
    router_rules_release(rules);
    cJSON_Delete(context);
    result->handled_at_ms = claw_utils_time_now_ms();
}
static void worker(void *arg)
{
    claw_event_router_handle_t h = arg;
    // One result belongs to the owner; do not put the large envelope on task stack.
    claw_event_router_result_t *result = calloc(1, sizeof(*result));
    for (;;) {
        router_lock(h);
        router_event_t *packet = h->head;
        if (packet) {
            h->head = packet->next;
            if (!h->head)
                h->tail = NULL;
            packet->next = NULL;
            --h->queued;
            h->active = packet;
        }
        bool done = h->stopping && !packet;
        router_unlock(h);
        if (done)
            break;
        if (!packet) {
            xSemaphoreTake(h->wake, pdMS_TO_TICKS(ROUTER_POLL_MS));
            continue;
        }
        // Allocation failure is reported, never an accepted event silently lost.
        if (result) {
            memset(result, 0, sizeof(*result));
            process_event(h, packet, result);
        }
        router_lock(h);
        if (result)
            h->last = *result;
        else {
            memset(&h->last, 0, sizeof(h->last));
            h->last.last_error = ESP_ERR_NO_MEM;
        }
        h->active = NULL;
        router_unlock(h);
        if (h->config.on_result) {
            callback_router = h;
            h->config.on_result(&packet->event, result ? result : &h->last, h->config.user_ctx);
            callback_router = NULL;
        }
        free_packet(packet);
    }
    free(result);
    atomic_store(&h->running, false);
    claw_task_delete(NULL);
}

esp_err_t claw_event_router_create(const claw_event_router_config_t *config, claw_event_router_handle_t *out)
{
    if (!config || !out || !config->runtime || !config->rules_path || !config->rules_path[0])
        return ESP_ERR_INVALID_ARG;
    *out = NULL;
    claw_event_router_handle_t h = calloc(1, sizeof(*h));
    if (!h)
        return ESP_ERR_NO_MEM;
    h->config = *config;
#define DEFAULT(name, value)                                                                                           \
    if (!h->config.name)                                                                                               \
    h->config.name = value
    DEFAULT(max_rules, 32);
    DEFAULT(max_actions_per_rule, 8);
    DEFAULT(max_document_bytes, 128 * 1024);
    DEFAULT(event_queue_len, 16);
    DEFAULT(script_timeout_ms, 5000);
    DEFAULT(event_timeout_ms, 10000);
    DEFAULT(task_stack_bytes, 16384);
#undef DEFAULT
    if (h->config.max_rules > 128 || h->config.max_actions_per_rule > 16 || h->config.max_document_bytes > 256 * 1024 ||
        h->config.event_queue_len > 64 || h->config.script_timeout_ms > 30000 || h->config.event_timeout_ms > 120000 ||
        h->config.task_stack_bytes < 8192 || h->config.task_stack_bytes > 64 * 1024) {
        free(h);
        return ESP_ERR_INVALID_ARG;
    }
    h->rules_path = strdup(config->rules_path);
    h->recovery_path = config->recovery_rules_path ? strdup(config->recovery_rules_path) : NULL;
    h->config.rules_path = h->rules_path;
    h->config.recovery_rules_path = h->recovery_path;
    h->mutex = xSemaphoreCreateMutex();
    h->edits = xSemaphoreCreateMutex();
    h->lifecycle = xSemaphoreCreateMutex();
    h->wake = xSemaphoreCreateCounting(1, 0);
    atomic_init(&h->running, false);
    esp_err_t err = ESP_ERR_NO_MEM;
    if (!h->rules_path || (config->recovery_rules_path && !h->recovery_path) || !h->mutex || !h->edits ||
        !h->lifecycle || !h->wake)
        goto fail;
    err = router_rules_load(h, true);
    if (err != ESP_OK)
        goto fail;
    *out = h;
    return ESP_OK;
fail:
    if (h->mutex)
        vSemaphoreDelete(h->mutex);
    if (h->edits)
        vSemaphoreDelete(h->edits);
    if (h->lifecycle)
        vSemaphoreDelete(h->lifecycle);
    if (h->wake)
        vSemaphoreDelete(h->wake);
    router_rules_release(h->rules);
    free(h->rules_path);
    free(h->recovery_path);
    free(h);
    return err;
}
esp_err_t claw_event_router_start(claw_event_router_handle_t h)
{
    if (!h)
        return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(h->lifecycle, portMAX_DELAY);
    router_lock(h);
    esp_err_t err = ESP_OK;
    if (h->stopping)
        err = ESP_ERR_INVALID_STATE;
    else if (!h->started) {
        const claw_task_config_t task = {.name = "event_router",
                                         .stack_size = h->config.task_stack_bytes,
                                         .priority = 3,
                                         .core_id = tskNO_AFFINITY,
                                         .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM};
        atomic_store(&h->running, true);
        if (claw_task_create(&task, worker, h, NULL) != pdPASS) {
            atomic_store(&h->running, false);
            err = ESP_ERR_NO_MEM;
        } else
            h->started = true;
    }
    router_unlock(h);
    xSemaphoreGive(h->lifecycle);
    return err;
}
esp_err_t claw_event_router_stop(claw_event_router_handle_t h, uint32_t wait_ms)
{
    if (!h)
        return ESP_ERR_INVALID_ARG;
    if (callback_router == h)
        return ESP_ERR_INVALID_STATE;
    int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    if (!xSemaphoreTake(h->lifecycle, pdMS_TO_TICKS(wait_ms)))
        return ESP_ERR_TIMEOUT;
    claw_lua_job_id_t id;
    router_lock(h);
    h->stopping = true;
    memcpy(id, h->active_job, sizeof(id));
    xSemaphoreGive(h->wake);
    router_unlock(h);
    if (id[0])
        (void)claw_lua_runtime_cancel(h->config.runtime, id, &control_context);
    while (atomic_load(&h->running) && esp_timer_get_time() < deadline)
        vTaskDelay(pdMS_TO_TICKS(1));
    esp_err_t err = atomic_load(&h->running) ? ESP_ERR_TIMEOUT : ESP_OK;
    xSemaphoreGive(h->lifecycle);
    return err;
}
esp_err_t claw_event_router_delete(claw_event_router_handle_t h)
{
    if (!h)
        return ESP_OK;
    if (callback_router == h || atomic_load(&h->running) || (h->started && !h->stopping))
        return ESP_ERR_INVALID_STATE;
    router_rules_release(h->rules);
    vSemaphoreDelete(h->mutex);
    vSemaphoreDelete(h->edits);
    vSemaphoreDelete(h->lifecycle);
    vSemaphoreDelete(h->wake);
    free(h->rules_path);
    free(h->recovery_path);
    free(h);
    return ESP_OK;
}
esp_err_t claw_event_router_cancel_event(claw_event_router_handle_t h, const char *id,
                                         const claw_execution_context_t *ctx)
{
    if (!h || !id || !id[0] || !context_valid(ctx))
        return ESP_ERR_INVALID_ARG;
    claw_lua_job_id_t job = {0};
    esp_err_t err = ESP_ERR_NOT_FOUND;
    router_lock(h);
    router_event_t *p = h->active;
    if (p && !strcmp(p->event.event_id, id) && owned(p, ctx)) {
        p->cancelled = true;
        memcpy(job, h->active_job, sizeof(job));
        err = ESP_OK;
    }
    for (p = h->head; p; p = p->next)
        if (!strcmp(p->event.event_id, id) && owned(p, ctx)) {
            p->cancelled = true;
            err = ESP_OK;
        }
    router_unlock(h);
    if (job[0])
        (void)claw_lua_runtime_cancel(h->config.runtime, job, &control_context);
    return err;
}
esp_err_t claw_event_router_purge_queue(claw_event_router_handle_t h, const char *type, const char *source,
                                        const claw_execution_context_t *ctx, size_t *cancelled)
{
    if (!h || !context_valid(ctx) || !cancelled)
        return ESP_ERR_INVALID_ARG;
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
    if (!h || !out)
        return ESP_ERR_INVALID_ARG;
    router_lock(h);
    *out = h->last;
    router_unlock(h);
    return ESP_OK;
}
