/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_scheduler_internal.h"
#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_task.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

#define SCHEDULER_MAX_TICK_MS 60000
#define SCHEDULER_STOP_POLL_MS 10
#define SCHEDULER_EVENT_PAYLOAD_BYTES (CLAW_SCHEDULER_PAYLOAD_LEN + 512)

struct claw_scheduler_t {
    claw_scheduler_config_t config;
    char schedules_path[CLAW_SCHEDULER_PATH_BUF_LEN];
    char recovery_path[CLAW_SCHEDULER_PATH_BUF_LEN];
    char state_path[CLAW_SCHEDULER_PATH_BUF_LEN];
    SemaphoreHandle_t mutex;
    SemaphoreHandle_t wake;
    claw_scheduler_entry_t *entries;
    claw_scheduler_entry_t *backup; // One mutation at a time, protected by mutex.
    size_t capacity;
    bool time_valid;
    bool started; // Lifecycle calls are serialized by the host.
    atomic_bool running;
    atomic_bool stopping;
};
static const char *TAG = "claw_scheduler";

static void scheduler_lock(claw_scheduler_handle_t handle)
{
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
}

static void scheduler_unlock(claw_scheduler_handle_t handle)
{
    xSemaphoreGive(handle->mutex);
}

static claw_scheduler_entry_t *scheduler_find(claw_scheduler_handle_t handle, const char *id)
{
    for (size_t i = 0; i < handle->capacity; ++i) {
        if (handle->entries[i].occupied && !strcmp(handle->entries[i].item.id, id)) {
            return &handle->entries[i];
        }
    }
    return NULL;
}

static esp_err_t scheduler_refresh(claw_scheduler_handle_t handle, claw_scheduler_entry_t *entry, int64_t now)
{
    if (!entry->item.enabled) {
        entry->status = CLAW_SCHEDULER_STATUS_DISABLED;
        entry->next_fire_ms = -1;
        return ESP_OK;
    }
    if (entry->status == CLAW_SCHEDULER_STATUS_PAUSED) {
        return ESP_OK;
    }
    bool relative = entry->item.kind == CLAW_SCHEDULER_ITEM_INTERVAL && !entry->item.start_at_ms && !entry->item.end_at_ms;
    if (!handle->time_valid && !relative) {
        entry->status = CLAW_SCHEDULER_STATUS_SCHEDULED;
        entry->next_fire_ms = -1;
        return ESP_OK;
    }
    esp_err_t err = claw_scheduler_compute_next_fire(&entry->item, now, entry->run_count, &entry->next_fire_ms);
    entry->last_error_code = err;
    entry->status = err != ESP_OK ? CLAW_SCHEDULER_STATUS_ERROR : entry->next_fire_ms < 0 ?
                    CLAW_SCHEDULER_STATUS_COMPLETED : CLAW_SCHEDULER_STATUS_SCHEDULED;
    return err;
}

static esp_err_t scheduler_save_state(claw_scheduler_handle_t handle)
{
    esp_err_t err = claw_scheduler_save_state(handle->state_path, handle->entries, handle->capacity);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Runtime state persistence failed: %s", esp_err_to_name(err));
    }
    return err;
}

static esp_err_t scheduler_save_definition(claw_scheduler_handle_t handle)
{
    esp_err_t err = claw_scheduler_save_items(handle->schedules_path, handle->entries, handle->capacity);
    // Once definitions commit, report success even if the best-effort state checkpoint fails.
    // Rolling back only RAM at this point would disagree with durable definitions.
    if (err == ESP_OK) {
        (void)scheduler_save_state(handle);
    }
    return err;
}

static esp_err_t scheduler_load(claw_scheduler_handle_t handle)
{
    for (size_t i = 0; i < handle->capacity; ++i) {
        if ((handle->entries[i].publishing || handle->entries[i].pending_event_id[0])) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    claw_scheduler_item_t *items = calloc(handle->capacity, sizeof(*items));
    claw_scheduler_entry_t *entries = calloc(handle->capacity, sizeof(*entries));
    if (!items || !entries) {
        free(items);
        free(entries);
        return ESP_ERR_NO_MEM;
    }
    size_t count = 0;
    esp_err_t err = claw_scheduler_load_items(handle->schedules_path, items, handle->capacity, &count);
    // Corrupt user data is never silently replaced with recovery defaults.
    if (err == ESP_ERR_NOT_FOUND && handle->recovery_path[0]) {
        err = claw_scheduler_load_items(handle->recovery_path, items, handle->capacity, &count);
    }
    if (err == ESP_ERR_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err != ESP_OK) {
        goto done;
    }
    for (size_t i = 0; i < count; ++i) {
        entries[i].occupied = true;
        entries[i].item = items[i];
        entries[i].status = items[i].enabled ? CLAW_SCHEDULER_STATUS_SCHEDULED : CLAW_SCHEDULER_STATUS_DISABLED;
        entries[i].next_fire_ms = -1;
    }
    err = claw_scheduler_load_state(handle->state_path, entries, handle->capacity);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        goto done;
    }
    for (size_t i = 0; i < count; ++i) {
        // Never replay a past tick on restart. Refresh from now, retaining counts and pause state.
        if (handle->config.await_completion && entries[i].status == CLAW_SCHEDULER_STATUS_RUNNING) {
            // An interrupted accepted operation is uncertain; do not replay it.
            entries[i].status = CLAW_SCHEDULER_STATUS_ERROR;
            entries[i].last_error_code = ESP_ERR_INVALID_STATE;
        }
        if (entries[i].status == CLAW_SCHEDULER_STATUS_ERROR) {
            entries[i].next_fire_ms = -1;
            continue;
        }
        err = scheduler_refresh(handle, &entries[i], claw_scheduler_now_ms());
        if (err != ESP_OK) {
            goto done;
        }
    }
    memcpy(handle->entries, entries, handle->capacity * sizeof(*entries));
    err = ESP_OK;
done:
    free(items);
    free(entries);
    return err;
}

static void scheduler_snapshot(const claw_scheduler_entry_t *entry, claw_scheduler_snapshot_t *out)
{
    *out = (claw_scheduler_snapshot_t) {
        .item = entry->item, .status = entry->status, .next_fire_ms = entry->next_fire_ms,
        .last_fire_ms = entry->last_fire_ms, .last_success_ms = entry->last_success_ms,
        .run_count = entry->run_count, .missed_count = entry->missed_count, .last_error_code = entry->last_error_code,
    };
}

static esp_err_t scheduler_publish_event(claw_scheduler_handle_t handle, const claw_scheduler_entry_t *entry,
                                         int64_t planned, int64_t now)
{
    if (!handle->config.publish_event) {
        return ESP_ERR_INVALID_STATE;
    }
    claw_event_t *event = calloc(1, sizeof(*event));
    cJSON *root = cJSON_CreateObject();
    cJSON *payload = cJSON_Parse(entry->item.payload_json);
    char *rendered = NULL;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (!event || !root || !payload) {
        goto done;
    }
    if (!cJSON_AddItemToObject(root, "user_payload", payload)) {
        goto done;
    }
    payload = NULL;
    // Millisecond epochs are decimal strings: the device's Lua numbers cannot represent them exactly.
    char planned_text[24], now_text[24];
    snprintf(planned_text, sizeof(planned_text), "%" PRId64, planned);
    snprintf(now_text, sizeof(now_text), "%" PRId64, now);
    if (!cJSON_AddStringToObject(root, "schedule_id", entry->item.id) ||
            !cJSON_AddStringToObject(root, "planned_time_ms", planned_text) ||
            !cJSON_AddStringToObject(root, "fire_time_ms", now_text) ||
            !cJSON_AddStringToObject(root, "kind", entry->item.kind == CLAW_SCHEDULER_ITEM_ONCE ? "once" :
                                     entry->item.kind == CLAW_SCHEDULER_ITEM_INTERVAL ? "interval" : "cron") ||
            !cJSON_AddNumberToObject(root, "run_count", entry->run_count + 1)) {
        goto done;
    }
    rendered = cJSON_PrintUnformatted(root);
    if (!rendered) {
        goto done;
    }
    if (strlen(rendered) > SCHEDULER_EVENT_PAYLOAD_BYTES) {
        err = ESP_ERR_INVALID_SIZE;
        goto done;
    }
    strcpy(event->event_id, entry->pending_event_id);
    strlcpy(event->source, "scheduler", sizeof(event->source));
    strlcpy(event->event_type, entry->item.event_type, sizeof(event->event_type));
    strlcpy(event->source_channel, entry->item.source_channel, sizeof(event->source_channel));
    strlcpy(event->chat_id, entry->item.chat_id, sizeof(event->chat_id));
    strlcpy(event->message_id, entry->item.event_key, sizeof(event->message_id));
    snprintf(event->correlation_id, sizeof(event->correlation_id), "%s:%" PRId64, entry->item.id, planned);
    strlcpy(event->content_type, entry->item.content_type, sizeof(event->content_type));
    event->timestamp_ms = now;
    event->text = (char *)entry->item.text; // Publisher borrows immutable text for this call.
    event->payload_json = rendered;
    event->session_policy = CLAW_SESSION_POLICY_TRIGGER;
    if (!strcmp(entry->item.session_policy, "chat")) {
        event->session_policy = CLAW_SESSION_POLICY_CHAT;
    } else if (!strcmp(entry->item.session_policy, "global")) {
        event->session_policy = CLAW_SESSION_POLICY_GLOBAL;
    } else if (!strcmp(entry->item.session_policy, "ephemeral")) {
        event->session_policy = CLAW_SESSION_POLICY_EPHEMERAL;
    } else if (!strcmp(entry->item.session_policy, "nosave")) {
        event->session_policy = CLAW_SESSION_POLICY_NOSAVE;
    }
    err = handle->config.publish_event(event, handle->config.publish_ctx);
done:
    free(rendered);
    cJSON_Delete(payload);
    cJSON_Delete(root);
    free(event);
    return err;
}

// Called locked. Success means all selected routing actions completed.
static void finish_fire(claw_scheduler_handle_t handle, claw_scheduler_entry_t *entry, esp_err_t result)
{
    entry->pending_event_id[0] = 0;
    entry->completion_received = false;
    entry->last_error_code = result;
    if (result == ESP_OK) {
        entry->last_success_ms = claw_scheduler_now_ms();
        ++entry->run_count;
        entry->status = entry->paused_after_fire ? CLAW_SCHEDULER_STATUS_PAUSED : CLAW_SCHEDULER_STATUS_SCHEDULED;
        if (entry->item.kind == CLAW_SCHEDULER_ITEM_ONCE) {
            entry->next_fire_ms = -1;
            if (!entry->paused_after_fire) {
                entry->status = CLAW_SCHEDULER_STATUS_COMPLETED;
            }
        } else {
            (void)scheduler_refresh(handle, entry, claw_scheduler_now_ms());
        }
    } else {
        entry->status = CLAW_SCHEDULER_STATUS_ERROR;
        entry->next_fire_ms = -1;
    }
}

esp_err_t claw_scheduler_complete_event(claw_scheduler_handle_t handle, const char *id, esp_err_t result)
{
    if (!handle || !id || !id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    scheduler_lock(handle);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    for (size_t i = 0; i < handle->capacity; i++) {
        claw_scheduler_entry_t *entry = &handle->entries[i];
        if (!entry->occupied || strcmp(entry->pending_event_id, id)) {
            continue;
        }
        if (entry->completion_received) {
            break;
        }
        if (entry->publishing) {
            entry->completion_received = true;
            entry->completion_result = result;
            err = ESP_OK;
        } else {
            finish_fire(handle, entry, result);
            err = handle->config.persist_after_fire ? scheduler_save_state(handle) : ESP_OK;
        }
        break;
    }
    scheduler_unlock(handle);
    return err;
}

// Entry and receipt are pinned before invoking the borrowed publisher.
static esp_err_t scheduler_fire(claw_scheduler_handle_t handle, claw_scheduler_entry_t *entry, bool immediate)
{
    if (entry->publishing || entry->pending_event_id[0] || atomic_load(&handle->stopping) || entry->run_count == INT_MAX) {
        return ESP_ERR_INVALID_STATE;
    }
    int64_t now = claw_scheduler_now_ms();
    int64_t planned = immediate ? now : entry->next_fire_ms;
    entry->paused_after_fire = entry->status == CLAW_SCHEDULER_STATUS_PAUSED;
    entry->publishing = true;
    entry->status = CLAW_SCHEDULER_STATUS_RUNNING;
    entry->last_fire_ms = now;
    entry->last_error_code = ESP_OK;
    snprintf(entry->pending_event_id, sizeof(entry->pending_event_id), "sch-%08" PRIx32 "-%08" PRIx32,
             (uint32_t)now, esp_random());
    // Checkpoint uncertainty before publishing an operation that may have side effects.
    if (handle->config.await_completion && handle->config.persist_after_fire && scheduler_save_state(handle) != ESP_OK) {
        entry->publishing = false;
        finish_fire(handle, entry, ESP_FAIL);
        return ESP_FAIL;
    }
    scheduler_unlock(handle);
    esp_err_t err = scheduler_publish_event(handle, entry, planned, now);
    scheduler_lock(handle);
    entry->publishing = false;
    if (err != ESP_OK || !handle->config.await_completion) {
        finish_fire(handle, entry, err);
    } else if (entry->completion_received) {
        finish_fire(handle, entry, entry->completion_result);
    }
    return err; // Publication accepted; use snapshot for the eventual action result.
}

static void scheduler_worker(void *ctx)
{
    claw_scheduler_handle_t handle = ctx;
    while (!atomic_load(&handle->stopping)) {
        scheduler_lock(handle);
        bool changed = false;
        int64_t now = claw_scheduler_now_ms();
        for (size_t i = 0; i < handle->capacity && !atomic_load(&handle->stopping); ++i) {
            claw_scheduler_entry_t *entry = &handle->entries[i];
            if (!entry->occupied || entry->publishing || !entry->item.enabled ||
                    entry->status != CLAW_SCHEDULER_STATUS_SCHEDULED || entry->next_fire_ms <= 0 || entry->next_fire_ms > now) {
                continue;
            }
            changed = true;
            if (now - entry->next_fire_ms > handle->config.tick_ms) {
                if (entry->missed_count < INT_MAX) {
                    ++entry->missed_count;
                }
                (void)scheduler_refresh(handle, entry, now);
            } else {
                (void)scheduler_fire(handle, entry, false);
            }
        }
        if (changed && handle->config.persist_after_fire) {
            (void)scheduler_save_state(handle);
        }
        scheduler_unlock(handle);
        if (!atomic_load(&handle->stopping)) {
            xSemaphoreTake(handle->wake, pdMS_TO_TICKS(handle->config.tick_ms));
        }
    }
    atomic_store(&handle->running, false);
    claw_task_delete(NULL);
}

esp_err_t claw_scheduler_create(const claw_scheduler_config_t *config, claw_scheduler_handle_t *out)
{
    if (!config || !out || !config->schedules_path || !config->schedules_path[0] ||
            strlen(config->schedules_path) >= CLAW_SCHEDULER_PATH_BUF_LEN ||
            (config->recovery_schedules_path && strlen(config->recovery_schedules_path) >= CLAW_SCHEDULER_PATH_BUF_LEN) ||
            !config->max_items || config->max_items > CLAW_SCHEDULER_MAX_ITEMS || !config->tick_ms ||
            config->tick_ms > SCHEDULER_MAX_TICK_MS || !config->task_stack_size || !config->publish_event) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_scheduler_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    handle->config = *config;
    handle->capacity = config->max_items;
    strlcpy(handle->schedules_path, config->schedules_path, sizeof(handle->schedules_path));
    if (config->recovery_schedules_path) {
        strlcpy(handle->recovery_path, config->recovery_schedules_path, sizeof(handle->recovery_path));
    }
    handle->config.schedules_path = handle->schedules_path;
    handle->config.recovery_schedules_path = handle->recovery_path;
    atomic_init(&handle->running, false);
    atomic_init(&handle->stopping, false);
    esp_err_t err = claw_scheduler_build_state_path(handle->schedules_path, handle->state_path, sizeof(handle->state_path));
    if (err != ESP_OK) {
        goto failed;
    }
    handle->mutex = xSemaphoreCreateMutex();
    handle->wake = xSemaphoreCreateCounting(1, 0);
    handle->entries = calloc(handle->capacity, sizeof(*handle->entries));
    handle->backup = calloc(1, sizeof(*handle->backup));
    if (!handle->mutex || !handle->wake || !handle->entries || !handle->backup) {
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    err = scheduler_load(handle);
    if (err != ESP_OK) {
        goto failed;
    }
    *out = handle;
    return ESP_OK;
failed:
    if (handle->mutex) {
        vSemaphoreDelete(handle->mutex);
    }
    if (handle->wake) {
        vSemaphoreDelete(handle->wake);
    }
    free(handle->entries);
    free(handle->backup);
    free(handle);
    return err;
}

esp_err_t claw_scheduler_start(claw_scheduler_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->started) {
        return atomic_load(&handle->stopping) ? ESP_ERR_INVALID_STATE : ESP_OK;
    }
    atomic_store(&handle->stopping, false);
    atomic_store(&handle->running, true);
    const claw_task_config_t task = {.name = "claw_scheduler", .stack_size = handle->config.task_stack_size,
                                     .priority = handle->config.task_priority, .core_id = handle->config.task_core, .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                                    };
    if (claw_task_create(&task, scheduler_worker, handle, NULL) != pdPASS) {
        atomic_store(&handle->running, false);
        return ESP_ERR_NO_MEM;
    }
    handle->started = true;
    return ESP_OK;
}

esp_err_t claw_scheduler_stop(claw_scheduler_handle_t handle, uint32_t wait_ms)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    atomic_store(&handle->stopping, true);
    xSemaphoreGive(handle->wake);
    int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    while (atomic_load(&handle->running)) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(SCHEDULER_STOP_POLL_MS));
    }
    handle->started = false;
    return ESP_OK;
}

esp_err_t claw_scheduler_delete(claw_scheduler_handle_t handle)
{
    if (!handle || handle->started || atomic_load(&handle->running)) {
        return ESP_ERR_INVALID_STATE;
    }
    // The host has already stopped new callers and waited for in-flight API calls.
    vSemaphoreDelete(handle->mutex);
    vSemaphoreDelete(handle->wake);
    free(handle->entries);
    free(handle->backup);
    free(handle);
    return ESP_OK;
}

esp_err_t claw_scheduler_reload(claw_scheduler_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    scheduler_lock(handle);
    esp_err_t err = scheduler_load(handle);
    scheduler_unlock(handle);
    return err;
}

static esp_err_t scheduler_put(claw_scheduler_handle_t handle, const claw_scheduler_item_t *item, bool update)
{
    if (!handle || !item) {
        return ESP_ERR_INVALID_ARG;
    }
    claw_scheduler_item_t *normalized = malloc(sizeof(*normalized));
    if (!normalized) {
        return ESP_ERR_NO_MEM;
    }
    *normalized = *item;
#define CHECK_TERMINATED(field) if (!memchr(item->field, 0, sizeof(item->field))) { free(normalized); return ESP_ERR_INVALID_SIZE; }
    CHECK_TERMINATED(id); CHECK_TERMINATED(event_type); CHECK_TERMINATED(event_key); CHECK_TERMINATED(source_channel);
    CHECK_TERMINATED(chat_id); CHECK_TERMINATED(content_type); CHECK_TERMINATED(session_policy); CHECK_TERMINATED(text);
    CHECK_TERMINATED(payload_json); CHECK_TERMINATED(cron_expr);
#undef CHECK_TERMINATED
    claw_scheduler_apply_defaults(normalized);
    esp_err_t err = claw_scheduler_validate_item(normalized);
    if (err != ESP_OK) {
        free(normalized);
        return err;
    }
    scheduler_lock(handle);
    claw_scheduler_entry_t *entry = scheduler_find(handle, normalized->id);
    if ((update && !entry) || (!update && entry) || (entry && (entry->publishing || entry->pending_event_id[0]))) {
        err = entry ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_FOUND;
        goto done;
    }
    if (!entry) {
        for (size_t i = 0; i < handle->capacity; ++i) {
            if (!handle->entries[i].occupied) {
                entry = &handle->entries[i];
                break;
            }
        }
    }
    if (!entry) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    *handle->backup = *entry;
    entry->occupied = true;
    entry->item = *normalized;
    if (!update) {
        entry->status = CLAW_SCHEDULER_STATUS_SCHEDULED;
    }
    err = scheduler_refresh(handle, entry, claw_scheduler_now_ms());
    if (err == ESP_OK) {
        err = scheduler_save_definition(handle);
    }
    if (err != ESP_OK) {
        *entry = *handle->backup;
    }
done:
    scheduler_unlock(handle);
    free(normalized);
    return err;
}

esp_err_t claw_scheduler_add(claw_scheduler_handle_t h, const claw_scheduler_item_t *i)
{
    return scheduler_put(h, i, false);
}

esp_err_t claw_scheduler_update(claw_scheduler_handle_t h, const claw_scheduler_item_t *i)
{
    return scheduler_put(h, i, true);
}

typedef enum { CHANGE_REMOVE, CHANGE_ENABLE, CHANGE_PAUSE, CHANGE_RESUME } scheduler_change_t;
static esp_err_t scheduler_change(claw_scheduler_handle_t handle, const char *id, scheduler_change_t change, bool enabled)
{
    if (!handle || !id || !id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    scheduler_lock(handle);
    claw_scheduler_entry_t *entry = scheduler_find(handle, id);
    esp_err_t err = entry ? (entry->publishing || entry->pending_event_id[0]) ? ESP_ERR_INVALID_STATE : ESP_OK : ESP_ERR_NOT_FOUND;
    if (err != ESP_OK) {
        goto done;
    }
    *handle->backup = *entry;
    if (change == CHANGE_REMOVE) {
        memset(entry, 0, sizeof(*entry));
    } else if (change == CHANGE_PAUSE) {
        entry->status = CLAW_SCHEDULER_STATUS_PAUSED;
    } else {
        if (change == CHANGE_ENABLE) {
            entry->item.enabled = enabled;
        }
        entry->status = CLAW_SCHEDULER_STATUS_SCHEDULED;
        err = scheduler_refresh(handle, entry, claw_scheduler_now_ms());
    }
    if (err == ESP_OK) {
        err = change == CHANGE_REMOVE || change == CHANGE_ENABLE ? scheduler_save_definition(handle) : scheduler_save_state(handle);
    }
    if (err != ESP_OK) {
        *entry = *handle->backup;
    }
done:
    scheduler_unlock(handle);
    return err;
}

esp_err_t claw_scheduler_remove(claw_scheduler_handle_t h, const char *id)
{
    return scheduler_change(h, id, CHANGE_REMOVE, false);
}

esp_err_t claw_scheduler_enable(claw_scheduler_handle_t h, const char *id, bool enabled)
{
    return scheduler_change(h, id, CHANGE_ENABLE, enabled);
}

esp_err_t claw_scheduler_pause(claw_scheduler_handle_t h, const char *id)
{
    return scheduler_change(h, id, CHANGE_PAUSE, false);
}

esp_err_t claw_scheduler_resume(claw_scheduler_handle_t h, const char *id)
{
    return scheduler_change(h, id, CHANGE_RESUME, false);
}

esp_err_t claw_scheduler_trigger_now(claw_scheduler_handle_t handle, const char *id)
{
    if (!handle || !id || !id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    scheduler_lock(handle);
    claw_scheduler_entry_t *entry = scheduler_find(handle, id);
    esp_err_t err = entry ? scheduler_fire(handle, entry, true) : ESP_ERR_NOT_FOUND;
    if (entry) {
        (void)scheduler_save_state(handle);
    }
    scheduler_unlock(handle);
    return err;
}

esp_err_t claw_scheduler_get_snapshot(claw_scheduler_handle_t handle, const char *id, claw_scheduler_snapshot_t *out)
{
    if (!handle || !id || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    scheduler_lock(handle);
    claw_scheduler_entry_t *entry = scheduler_find(handle, id);
    if (entry) {
        scheduler_snapshot(entry, out);
    }
    scheduler_unlock(handle);
    return entry ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t claw_scheduler_list(claw_scheduler_handle_t handle, claw_scheduler_snapshot_t *items, size_t capacity, size_t *count)
{
    if (!handle || !count || (!items && capacity)) {
        return ESP_ERR_INVALID_ARG;
    }
    scheduler_lock(handle);
    *count = 0;
    for (size_t i = 0; i < handle->capacity; ++i) {
        if (handle->entries[i].occupied) {
            ++*count;
        }
    }
    esp_err_t err = *count > capacity ? ESP_ERR_INVALID_SIZE : ESP_OK;
    if (err == ESP_OK) {
        size_t index = 0;
        for (size_t i = 0; i < handle->capacity; ++i) {
            if (handle->entries[i].occupied) {
                scheduler_snapshot(&handle->entries[i], &items[index++]);
            }
        }
    }
    scheduler_unlock(handle);
    return err;
}

static esp_err_t scheduler_json(claw_scheduler_handle_t handle, const char *id, char **out)
{
    if (!handle || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    cJSON *root = id ? NULL : cJSON_CreateArray();
    if (!id && !root) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_OK;
    scheduler_lock(handle);
    if (id) {
        claw_scheduler_entry_t *entry = scheduler_find(handle, id);
        err = entry ? claw_scheduler_entry_to_json(entry, true, &root) : ESP_ERR_NOT_FOUND;
    } else {
        for (size_t i = 0; i < handle->capacity && err == ESP_OK; ++i) {
            if (!handle->entries[i].occupied) {
                continue;
            }
            cJSON *object = NULL;
            err = claw_scheduler_entry_to_json(&handle->entries[i], true, &object);
            if (err == ESP_OK && !cJSON_AddItemToArray(root, object)) {
                cJSON_Delete(object);
                err = ESP_ERR_NO_MEM;
            }
        }
    }
    scheduler_unlock(handle);
    if (err == ESP_OK) {
        *out = cJSON_PrintUnformatted(root);
        if (!*out) {
            err = ESP_ERR_NO_MEM;
        }
    }
    cJSON_Delete(root);
    return err;
}

esp_err_t claw_scheduler_list_json(claw_scheduler_handle_t h, char **out)
{
    return scheduler_json(h, NULL, out);
}

esp_err_t claw_scheduler_get_state_json(claw_scheduler_handle_t h, const char *id, char **out)
{
    return scheduler_json(h, id, out);
}

esp_err_t claw_scheduler_handle_time_sync(claw_scheduler_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    scheduler_lock(handle);
    handle->time_valid = true;
    esp_err_t err = ESP_OK;
    int64_t now = claw_scheduler_now_ms();
    for (size_t i = 0; i < handle->capacity; ++i) {
        claw_scheduler_entry_t *entry = &handle->entries[i];
        if (entry->occupied && !entry->publishing && !entry->pending_event_id[0] && entry->status != CLAW_SCHEDULER_STATUS_ERROR &&
                scheduler_refresh(handle, entry, now) != ESP_OK) {
            err = ESP_FAIL;
        }
    }
    (void)scheduler_save_state(handle);
    scheduler_unlock(handle);
    xSemaphoreGive(handle->wake);
    return err;
}
