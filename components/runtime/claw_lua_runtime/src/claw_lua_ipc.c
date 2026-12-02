/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// The endpoint outlives a closed job while a driver, observer or sender retains it.
#include "claw_lua_internal.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"

typedef struct {
    size_t length;
    claw_ipc_lease_t lease;
} ipc_slot_t;

struct claw_lua_ipc_t {
    atomic_uint refs, signals;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t wake;
    claw_lua_budget_handle_t budget;
    claw_lua_ipc_handle_t observer;
    unsigned depth, item_bytes, count, head;
    unsigned peak_count, backing_allocations;
    unsigned char *stream;
    size_t stream_bytes, available, read_at;
    bool writer;
    uint64_t dropped;
    size_t stride;
    unsigned char *slots;
    bool closed, terminal, soft_cancel;
    uint64_t sequence;
    char *progress;
};

static ipc_slot_t *slot_at(claw_lua_ipc_handle_t e, unsigned index)
{
    return (ipc_slot_t *)(e->slots + e->stride * index);
}

esp_err_t claw_lua_ipc_create(claw_lua_budget_handle_t budget, const claw_lua_ipc_config_t *cfg,
                              claw_lua_ipc_handle_t observer, claw_lua_ipc_handle_t *out)
{
    *out = NULL;
    unsigned depth = cfg ? cfg->depth : 0, bytes = cfg ? cfg->item_bytes : 0;
    if (!!depth != !!bytes || depth > CLAW_IPC_MAX_DEPTH || bytes > CLAW_IPC_MAX_BYTES ||
            (cfg && cfg->stream_bytes > CLAW_IPC_MAX_STREAM_BYTES)) {
        return ESP_ERR_INVALID_ARG;
    }
    claw_lua_ipc_handle_t e = calloc(1, sizeof(*e));
    if (!e) {
        return ESP_ERR_NO_MEM;
    }
    e->lock = xSemaphoreCreateMutex();
    if (!e->lock) {
        free(e);
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&e->refs, 1);
    atomic_init(&e->signals, 0);
    e->budget = budget;
    claw_lua_budget_retain(budget);
    e->wake = xSemaphoreCreateCounting(1, 0);
    e->depth = depth;
    e->item_bytes = bytes;
    const size_t align = _Alignof(ipc_slot_t);
    e->stride = (sizeof(ipc_slot_t) + bytes + align - 1) / align * align;
    if (depth) {
        e->slots = claw_lua_budget_resize(budget, NULL, 0, depth * e->stride);
    }
    e->stream_bytes = cfg ? cfg->stream_bytes : 0;
    if (e->stream_bytes) {
        e->stream = claw_lua_budget_resize(budget, NULL, 0, e->stream_bytes);
    }
    if (!e->wake || (depth && !e->slots) || (e->stream_bytes && !e->stream)) {
        claw_lua_ipc_release(e);
        return ESP_ERR_NO_MEM;
    }
    e->observer = observer;
    e->backing_allocations = (depth != 0) + (e->stream_bytes != 0);
    if (observer) {
        claw_lua_ipc_retain(observer);
    }
    *out = e;
    return ESP_OK;
}

void claw_lua_ipc_retain(claw_lua_ipc_handle_t e)
{
    if (e) {
        atomic_fetch_add(&e->refs, 1);
    }
}

static void clear_slots(claw_lua_ipc_handle_t e)
{
    // Closed first: nobody can read or append while producer callbacks run.
    while (e->count) {
        ipc_slot_t *slot = slot_at(e, e->head);
        if (slot->lease.release) {
            slot->lease.release(slot->lease.object);
        }
        e->head = (e->head + 1) % e->depth;
        e->count--;
    }
    if (e->slots) {
        claw_lua_budget_resize(e->budget, e->slots, e->depth * e->stride, 0);
        e->slots = NULL;
    }
    if (e->stream) {
        claw_lua_budget_resize(e->budget, e->stream, e->stream_bytes, 0);
        e->stream = NULL;
    }
}

void claw_lua_ipc_release(claw_lua_ipc_handle_t e)
{
    if (!e || atomic_fetch_sub(&e->refs, 1) != 1) {
        return;
    }
    clear_slots(e);
    if (e->progress) {
        claw_lua_budget_resize(e->budget, e->progress, CLAW_IPC_PROGRESS_BYTES + 1, 0);
    }
    claw_lua_budget_release(e->budget);
    claw_lua_ipc_release(e->observer);
    if (e->wake) {
        vSemaphoreDelete(e->wake);
    }
    vSemaphoreDelete(e->lock);
    free(e);
}

void claw_lua_ipc_signal(claw_lua_ipc_handle_t e, unsigned bits)
{
    if (!e) {
        return;
    }
    if (bits) {
        atomic_fetch_or(&e->signals, bits);
    }
    xSemaphoreGive(e->wake);
}

bool claw_lua_ipc_signal_from_isr(claw_lua_ipc_handle_t e)
{
    if (!e) {
        return false;
    }
    atomic_fetch_or(&e->signals, CLAW_IPC_DRIVER);
#ifdef ESP_PLATFORM
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(e->wake, &woken);
    return woken == pdTRUE;
#else
    xSemaphoreGive(e->wake);
    return false;
#endif
}

void claw_lua_ipc_clear_signal(claw_lua_ipc_handle_t e, unsigned bits)
{
    if (e) {
        atomic_fetch_and(&e->signals, ~bits);
    }
}

void claw_lua_ipc_finish(claw_lua_ipc_handle_t e)
{
    if (!e) {
        return;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    e->closed = true;
    xSemaphoreGive(e->lock);
    clear_slots(e);
    claw_lua_ipc_signal(e, 0);
}

void claw_lua_ipc_publish_terminal(claw_lua_ipc_handle_t e)
{
    xSemaphoreTake(e->lock, portMAX_DELAY);
    e->terminal = true;
    claw_lua_ipc_signal(e->observer, 0);
    xSemaphoreGive(e->lock);
}

bool claw_lua_ipc_is_closed(claw_lua_ipc_handle_t e)
{
    xSemaphoreTake(e->lock, portMAX_DELAY);
    bool closed = e->closed;
    xSemaphoreGive(e->lock);
    return closed;
}

void claw_lua_ipc_unwatch(claw_lua_ipc_handle_t e)
{
    if (!e) {
        return;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    claw_lua_ipc_handle_t observer = e->observer;
    e->observer = NULL;
    xSemaphoreGive(e->lock);
    claw_lua_ipc_release(observer);
}

bool claw_lua_ipc_pinned(claw_lua_ipc_handle_t e)
{
    if (!e) {
        return false;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    bool pinned = e->observer != NULL;
    xSemaphoreGive(e->lock);
    return pinned;
}

size_t claw_lua_ipc_item_bytes(claw_lua_ipc_handle_t e)
{
    return e ? e->item_bytes : 0;
}

static esp_err_t push(claw_lua_ipc_handle_t e, const void *data, size_t length, claw_ipc_lease_t lease)
{
    if (!e) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (e->closed) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!e->depth) {
        err = ESP_ERR_NOT_SUPPORTED;
    } else if (length > e->item_bytes) {
        err = ESP_ERR_INVALID_SIZE;
    } else if (e->count == e->depth) {
        err = CLAW_LUA_ERR_BUSY;
    } else {
        ipc_slot_t *slot = slot_at(e, (e->head + e->count) % e->depth);
        slot->length = length;
        slot->lease = lease;
        if (length) {
            memcpy(slot + 1, data, length);
        }
        e->count++;
        if (e->count > e->peak_count) {
            e->peak_count = e->count;
        }
        claw_lua_ipc_signal(e, 0);
    }
    xSemaphoreGive(e->lock);
    return err;
}

esp_err_t claw_lua_ipc_send(claw_lua_ipc_handle_t e, const void *data, size_t length)
{
    if (!data && length) {
        return ESP_ERR_INVALID_ARG;
    }
    return push(e, data, length, (claw_ipc_lease_t) {
        0
    });
}

esp_err_t claw_lua_ipc_send_typed(claw_lua_ipc_handle_t e, const void *type, const void *data, size_t length)
{
    if (!type || (!data && length)) {
        return ESP_ERR_INVALID_ARG;
    }
    return push(e, data, length, (claw_ipc_lease_t) {
        .type = type
    });
}

esp_err_t claw_lua_ipc_send_lease(claw_lua_ipc_handle_t e, claw_ipc_lease_t lease)
{
    if (!lease.object || !lease.type || !lease.release) {
        return ESP_ERR_INVALID_ARG;
    }
    return push(e, NULL, 0, lease);
}

static esp_err_t pop(claw_lua_ipc_handle_t e, const void *type, claw_ipc_lease_t *lease,
                     void *buffer, size_t capacity, size_t *length)
{
    if (!e || !e->depth) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (e->closed) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!e->count) {
        err = ESP_ERR_NOT_FINISHED;
    } else {
        ipc_slot_t *slot = slot_at(e, e->head);
        if (type != slot->lease.type) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else if (slot->length > capacity) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            if (length) {
                *length = slot->length;
            }
            if (slot->length) {
                memcpy(buffer, slot + 1, slot->length);
            }
            if (lease) {
                *lease = slot->lease;
            }
            e->head = (e->head + 1) % e->depth;
            e->count--;
        }
    }
    xSemaphoreGive(e->lock);
    return err;
}

esp_err_t claw_lua_ipc_recv(claw_lua_ipc_handle_t e, void *buffer, size_t capacity, size_t *length)
{
    if (!buffer || !length) {
        return ESP_ERR_INVALID_ARG;
    }
    return pop(e, NULL, NULL, buffer, capacity, length);
}

esp_err_t claw_lua_ipc_recv_lease(claw_lua_ipc_handle_t e, const void *type, claw_ipc_lease_t *lease)
{
    if (!type || !lease) {
        return ESP_ERR_INVALID_ARG;
    }
    return pop(e, type, lease, NULL, 0, NULL);
}

esp_err_t claw_lua_ipc_recv_typed(claw_lua_ipc_handle_t e, const void *type, void *buffer, size_t capacity, size_t *length)
{
    if (!type || !buffer || !length) {
        return ESP_ERR_INVALID_ARG;
    }
    return pop(e, type, NULL, buffer, capacity, length);
}

unsigned claw_lua_ipc_ready(claw_lua_ipc_handle_t e, unsigned mask)
{
    if (!e) {
        return 0;
    }
    unsigned ready = atomic_fetch_and(&e->signals, ~(mask & ~CLAW_IPC_LVGL)) & mask;
    xSemaphoreTake(e->lock, portMAX_DELAY);
    if (!e->closed && e->count) {
        ready |= CLAW_IPC_INBOX;
    }
    if (!e->closed && e->available) {
        ready |= CLAW_IPC_STREAM;
    }
    if (e->soft_cancel) {
        ready |= CLAW_IPC_CANCEL;
    }
    xSemaphoreGive(e->lock);
    return ready & mask;
}

bool claw_lua_ipc_sleep(claw_lua_ipc_handle_t e, int64_t deadline)
{
    if (!e) {
        return false;
    }
    TickType_t wait = portMAX_DELAY;
    if (deadline) {
        int64_t left = deadline - esp_timer_get_time();
        if (left <= 0) {
            return false;
        }
        uint64_t ms = ((uint64_t)left + 999) / 1000;
#ifdef ESP_PLATFORM
        uint64_t ticks = (ms * configTICK_RATE_HZ + 999) / 1000;
#else
        uint64_t ticks = pdMS_TO_TICKS(ms);
#endif
        wait = ticks >= portMAX_DELAY ? portMAX_DELAY - 1 : (TickType_t)ticks;
        if (!wait) {
            wait = 1;
        }
    }
    return xSemaphoreTake(e->wake, wait) == pdTRUE || (deadline && esp_timer_get_time() < deadline);
}

esp_err_t claw_lua_ipc_request_cancel(claw_lua_ipc_handle_t e)
{
    if (!e) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    bool closed = e->closed;
    if (!closed) {
        e->soft_cancel = true;
    }
    xSemaphoreGive(e->lock);
    if (!closed) {
        claw_lua_ipc_signal(e, 0);
    }
    return closed ? ESP_ERR_INVALID_STATE : ESP_OK;
}

bool claw_lua_ipc_cancel_requested(claw_lua_ipc_handle_t e)
{
    return (claw_lua_ipc_ready(e, CLAW_IPC_CANCEL) & CLAW_IPC_CANCEL) != 0;
}

void claw_lua_ipc_stats(claw_lua_ipc_handle_t e, claw_lua_ipc_stats_t *out)
{
    xSemaphoreTake(e->lock, portMAX_DELAY);
    *out = (claw_lua_ipc_stats_t) {
        .queued = e->closed ? 0 : e->count, .peak_queued = e->peak_count,
        .backing_allocations = e->backing_allocations,
        .stream_available = e->closed ? 0 : e->available, .stream_capacity = e->stream_bytes, .dropped_bytes = e->dropped
    };
    xSemaphoreGive(e->lock);
}

esp_err_t claw_lua_ipc_stream_claim(claw_lua_ipc_handle_t e)
{
    if (!e || !e->stream_bytes) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    esp_err_t err = e->closed ? ESP_ERR_INVALID_STATE : e->writer ? CLAW_LUA_ERR_BUSY : ESP_OK;
    if (err == ESP_OK) {
        e->writer = true;
    }
    xSemaphoreGive(e->lock);
    return err;
}

void claw_lua_ipc_stream_detach(claw_lua_ipc_handle_t e)
{
    if (!e) {
        return;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    e->writer = false;
    xSemaphoreGive(e->lock);
}

esp_err_t claw_lua_ipc_stream_write(claw_lua_ipc_handle_t e, const void *data, size_t bytes, size_t *written)
{
    if (!e || !data || !written) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    esp_err_t err = e->closed || !e->writer ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        size_t n = e->stream_bytes - e->available;
        if (n > bytes) {
            n = bytes;
        }
        size_t tail = (e->read_at + e->available) % e->stream_bytes;
        size_t first = e->stream_bytes - tail;
        if (first > n) {
            first = n;
        }
        memcpy(e->stream + tail, data, first);
        memcpy(e->stream, (const unsigned char *)data + first, n - first);
        e->available += n;
        e->dropped += bytes - n;
        *written = n;
        if (n) {
            claw_lua_ipc_signal(e, 0);
        }
    }
    xSemaphoreGive(e->lock);
    return err;
}

esp_err_t claw_lua_ipc_stream_read(claw_lua_ipc_handle_t e, void *buffer, size_t capacity, size_t *length)
{
    if (!e || !buffer || !length || !e->stream_bytes) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    esp_err_t err = e->closed ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        size_t n = e->available < capacity ? e->available : capacity;
        size_t first = e->stream_bytes - e->read_at;
        if (first > n) {
            first = n;
        }
        memcpy(buffer, e->stream + e->read_at, first);
        memcpy((unsigned char *)buffer + first, e->stream, n - first);
        e->available -= n;
        e->read_at = (e->read_at + n) % e->stream_bytes;
        *length = n;
    }
    xSemaphoreGive(e->lock);
    return err;
}

esp_err_t claw_lua_ipc_progress(claw_lua_ipc_handle_t e, const char *json, size_t len)
{
    if (!e || !json) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len > CLAW_IPC_PROGRESS_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    xSemaphoreTake(e->lock, portMAX_DELAY);
    if (e->closed) {
        xSemaphoreGive(e->lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (!e->progress) {
        e->progress = claw_lua_budget_resize(e->budget, NULL, 0, CLAW_IPC_PROGRESS_BYTES + 1);
        if (e->progress) {
            e->backing_allocations++;
        }
    }
    esp_err_t err = e->progress ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        memcpy(e->progress, json, len);
        e->progress[len] = 0;
        e->sequence++;
        claw_lua_ipc_signal(e->observer, 0);
    }
    xSemaphoreGive(e->lock);
    return err;
}

bool claw_lua_ipc_observed(claw_lua_ipc_handle_t e, uint64_t sequence, bool *terminal)
{
    xSemaphoreTake(e->lock, portMAX_DELAY);
    *terminal = e->terminal;
    bool changed = sequence != e->sequence;
    xSemaphoreGive(e->lock);
    return changed;
}

esp_err_t claw_lua_ipc_read_progress(claw_lua_ipc_handle_t e, uint64_t *sequence, char **json)
{
    *json = NULL;
    xSemaphoreTake(e->lock, portMAX_DELAY);
    esp_err_t err = ESP_ERR_NOT_FINISHED;
    if (e->progress) {
        *json = strdup(e->progress);
        err = *json ? ESP_OK : ESP_ERR_NO_MEM;
        if (*json) {
            *sequence = e->sequence;
        }
    }
    xSemaphoreGive(e->lock);
    return err;
}

claw_lua_ipc_handle_t claw_lua_ipc_self(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    return call ? call->ipc : NULL;
}

const char *claw_lua_ipc_app(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    return call ? call->app_id : NULL;
}

const char *claw_lua_ipc_instance(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    return call && call->app_id ? call->app_instance : NULL;
}

bool claw_lua_ipc_background(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    return call && call->background;
}

claw_lua_ipc_handle_t claw_lua_ipc_check_sender(lua_State *L, int index)
{
    claw_lua_ipc_handle_t *sender = luaL_checkudata(L, index, CLAW_IPC_SENDER_MT);
    luaL_argcheck(L, *sender != NULL, index, "sender is closed");
    return *sender;
}
