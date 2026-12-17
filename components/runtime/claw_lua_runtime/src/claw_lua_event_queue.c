/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Fixed-capacity task/ISR event queue backed by the unified Lua waker.
#include "claw_lua_internal.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_heap_caps.h"
#else
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif
#endif

#define EVENT_QUEUE_STACK_DROP_BYTES 64

struct claw_lua_event_queue_t {
    claw_lua_guard_t guard;
#ifdef ESP_PLATFORM
    portMUX_TYPE lock;
#else
    SemaphoreHandle_t lock;
#endif
    unsigned char *buffer;
    size_t capacity;
    size_t item_size;
    size_t head;
    size_t count;
    size_t peak_count;
    uint64_t dropped;
    claw_lua_event_queue_overflow_t overflow;
    claw_lua_event_queue_drop_cb_t on_drop;
    void *drop_ctx;
    claw_lua_waker_handle_t waker;
    bool waiting;
    bool closed;
};

static inline void eq_lock(claw_lua_event_queue_handle_t q)
{
#ifdef ESP_PLATFORM
    portENTER_CRITICAL(&q->lock);
#else
    xSemaphoreTake(q->lock, portMAX_DELAY);
#endif
}

static inline void eq_unlock(claw_lua_event_queue_handle_t q)
{
#ifdef ESP_PLATFORM
    portEXIT_CRITICAL(&q->lock);
#else
    xSemaphoreGive(q->lock);
#endif
}

static inline void eq_lock_isr(claw_lua_event_queue_handle_t q)
{
#ifdef ESP_PLATFORM
    portENTER_CRITICAL_ISR(&q->lock);
#else
    xSemaphoreTake(q->lock, portMAX_DELAY);
#endif
}

static inline void eq_unlock_isr(claw_lua_event_queue_handle_t q)
{
#ifdef ESP_PLATFORM
    portEXIT_CRITICAL_ISR(&q->lock);
#else
    xSemaphoreGive(q->lock);
#endif
}

static IRAM_ATTR unsigned char *eq_slot(claw_lua_event_queue_handle_t q, size_t index)
{
    return q->buffer + (index * q->item_size);
}

static bool eq_ready(void *ctx)
{
    claw_lua_event_queue_handle_t q = ctx;
    eq_lock(q);
    bool ready = q->count > 0 || q->closed;
    eq_unlock(q);
    return ready;
}

// Single-waiter binding: stores only the waker handle under lock and never retains the stack node.
static void eq_bind(void *ctx, claw_lua_wait_node_t *node)
{
    claw_lua_event_queue_handle_t q = ctx;
    claw_lua_waker_handle_t incoming = node ? node->waker : NULL;
    claw_lua_waker_handle_t old = NULL;
    if (incoming) {
        claw_lua_waker_retain(incoming);
    }
    eq_lock(q);
    if (incoming && q->waker != incoming) {
        old = q->waker;
        q->waker = incoming;
        incoming = NULL;
    }
    q->waiting = true;
    eq_unlock(q);
    // Release unused incoming ref or replaced waker strictly outside the spinlock.
    claw_lua_waker_release(incoming);
    claw_lua_waker_release(old);
}

static void eq_unbind(void *ctx, claw_lua_wait_node_t *node)
{
    (void)node;
    claw_lua_event_queue_handle_t q = ctx;
    eq_lock(q);
    q->waiting = false;
    eq_unlock(q);
}

static const claw_lua_wait_ops_t s_eq_wait_ops = {
    .ready = eq_ready,
    .bind = eq_bind,
    .unbind = eq_unbind,
};

static void eq_guard_release(claw_lua_guard_t *guard)
{
    claw_lua_event_queue_handle_t q = (claw_lua_event_queue_handle_t)guard;
    claw_lua_event_queue_delete(q);
}

esp_err_t claw_lua_event_queue_create(lua_State *L, const claw_lua_event_queue_config_t *config,
                                      claw_lua_event_queue_handle_t *out)
{
    if (!config || !out || !config->capacity || !config->item_size ||
            config->capacity > SIZE_MAX / config->item_size ||
            (config->overflow != CLAW_LUA_EVENT_QUEUE_DROP_NEWEST &&
             config->overflow != CLAW_LUA_EVENT_QUEUE_DROP_OLDEST)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
#ifdef ESP_PLATFORM
    claw_lua_event_queue_handle_t q = heap_caps_calloc(1, sizeof(*q), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    claw_lua_event_queue_handle_t q = calloc(1, sizeof(*q));
#endif
    if (!q) {
        return ESP_ERR_NO_MEM;
    }
#ifdef ESP_PLATFORM
    q->buffer = heap_caps_malloc(config->capacity * config->item_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    q->buffer = malloc(config->capacity * config->item_size);
#endif
    if (!q->buffer) {
        free(q);
        q = NULL;
        return ESP_ERR_NO_MEM;
    }
#ifdef ESP_PLATFORM
    q->lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
#else
    q->lock = xSemaphoreCreateMutex();
    if (!q->lock) {
        free(q->buffer);
        free(q);
        return ESP_ERR_NO_MEM;
    }
#endif
    q->capacity = config->capacity;
    q->item_size = config->item_size;
    q->overflow = config->overflow;
    q->on_drop = config->on_drop;
    q->drop_ctx = config->drop_ctx;
    if (L) {
        const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
        if (call && call->scope) {
            q->waker = claw_lua_scope_waker(call->scope);
            claw_lua_waker_retain(q->waker);
        }
        claw_lua_guard_attach(L, &q->guard, config->kind ? config->kind : "event_queue", eq_guard_release);
    }
    *out = q;
    return ESP_OK;
}

bool claw_lua_event_queue_push(claw_lua_event_queue_handle_t q, const void *item)
{
    if (!q || !item) {
        return false;
    }
    unsigned char stack_evicted[EVENT_QUEUE_STACK_DROP_BYTES];
    unsigned char *evicted = NULL;
    if (q->overflow == CLAW_LUA_EVENT_QUEUE_DROP_OLDEST && q->on_drop) {
        evicted = q->item_size <= sizeof(stack_evicted) ? stack_evicted : malloc(q->item_size);
    }
    bool accepted = false;
    bool has_evicted = false;
    claw_lua_waker_handle_t wake = NULL;

    eq_lock(q);
    if (!q->closed) {
        if (q->count == q->capacity) {
            if (q->overflow == CLAW_LUA_EVENT_QUEUE_DROP_NEWEST) {
                q->dropped++;
            } else {
                if (evicted) {
                    memcpy(evicted, eq_slot(q, q->head), q->item_size);
                    has_evicted = true;
                }
                q->head = (q->head + 1) % q->capacity;
                q->count--;
                q->dropped++;
                accepted = true;
            }
        } else {
            accepted = true;
        }
        if (accepted) {
            size_t tail = (q->head + q->count) % q->capacity;
            memcpy(eq_slot(q, tail), item, q->item_size);
            q->count++;
            if (q->count > q->peak_count) {
                q->peak_count = q->count;
            }
            if (q->waiting && q->waker) {
                wake = q->waker;
                claw_lua_waker_retain(wake);
            }
        }
    }
    eq_unlock(q);

    if (has_evicted && q->on_drop) {
        q->on_drop(evicted, q->drop_ctx);
    }
    if (evicted && evicted != stack_evicted) {
        free(evicted);
    }
    if (wake) {
        claw_lua_waker_wake(wake);
        claw_lua_waker_release(wake);
    }
    return accepted;
}

bool IRAM_ATTR claw_lua_event_queue_push_from_isr(claw_lua_event_queue_handle_t q, const void *item, bool *yield)
{
    if (yield) {
        *yield = false;
    }
    if (!q || !item || q->on_drop) {
        return false;
    }
    bool accepted = false;
    bool need_yield = false;

    eq_lock_isr(q);
    if (!q->closed) {
        if (q->count == q->capacity) {
            if (q->overflow == CLAW_LUA_EVENT_QUEUE_DROP_NEWEST) {
                q->dropped++;
            } else {
                q->head = (q->head + 1) % q->capacity;
                q->count--;
                q->dropped++;
                accepted = true;
            }
        } else {
            accepted = true;
        }
        if (accepted) {
            size_t tail = (q->head + q->count) % q->capacity;
            memcpy(eq_slot(q, tail), item, q->item_size);
            q->count++;
            if (q->count > q->peak_count) {
                q->peak_count = q->count;
            }
            // Wake inside the spinlock so concurrent eq_bind() cannot free a replaced waker first.
            if (q->waiting && q->waker) {
                need_yield = claw_lua_waker_wake_from_isr(q->waker);
            }
        }
    }
    eq_unlock_isr(q);

    if (yield) {
        *yield = need_yield;
    }
    return accepted;
}

bool claw_lua_event_queue_pop(claw_lua_event_queue_handle_t q, void *item)
{
    if (!q || !item) {
        return false;
    }
    bool popped = false;
    eq_lock(q);
    if (q->count > 0) {
        memcpy(item, eq_slot(q, q->head), q->item_size);
        q->head = (q->head + 1) % q->capacity;
        q->count--;
        popped = true;
    }
    eq_unlock(q);
    return popped;
}

claw_lua_wait_source_t claw_lua_event_queue_source(claw_lua_event_queue_handle_t q)
{
    if (!q) {
        return (claw_lua_wait_source_t) {
            0
        };
    }
    return (claw_lua_wait_source_t) {
        .ops = &s_eq_wait_ops,
        .ctx = q,
    };
}

void claw_lua_event_queue_stats(claw_lua_event_queue_handle_t q, claw_lua_event_queue_stats_t *out)
{
    if (!q || !out) {
        return;
    }
    eq_lock(q);
    *out = (claw_lua_event_queue_stats_t) {
        .count = q->count,
        .peak_count = q->peak_count,
        .capacity = q->capacity,
        .dropped = q->dropped,
        .closed = q->closed,
    };
    eq_unlock(q);
}

void claw_lua_event_queue_close(claw_lua_event_queue_handle_t q)
{
    if (!q) {
        return;
    }
    claw_lua_waker_handle_t wake = NULL;
    eq_lock(q);
    q->closed = true;
    if (q->waiting && q->waker) {
        wake = q->waker;
        claw_lua_waker_retain(wake);
    }
    if (!q->on_drop) {
        q->count = 0;
        q->head = 0;
    }
    eq_unlock(q);

    if (q->on_drop) {
        unsigned char stack_item[EVENT_QUEUE_STACK_DROP_BYTES];
        unsigned char *buf = q->item_size <= sizeof(stack_item) ? stack_item : malloc(q->item_size);
        for (;;) {
            bool has_item = false;
            eq_lock(q);
            if (q->count > 0) {
                if (buf) {
                    memcpy(buf, eq_slot(q, q->head), q->item_size);
                    has_item = true;
                }
                q->head = (q->head + 1) % q->capacity;
                q->count--;
            }
            eq_unlock(q);
            if (!has_item) {
                break;
            }
            q->on_drop(buf, q->drop_ctx);
        }
        if (buf && buf != stack_item) {
            free(buf);
        }
    }
    if (wake) {
        claw_lua_waker_wake(wake);
        claw_lua_waker_release(wake);
    }
}

void claw_lua_event_queue_delete(claw_lua_event_queue_handle_t q)
{
    if (!q) {
        return;
    }
    claw_lua_guard_detach(&q->guard);
    claw_lua_event_queue_close(q);
    claw_lua_waker_release(q->waker);
    q->waker = NULL;
#ifndef ESP_PLATFORM
    if (q->lock) {
        vSemaphoreDelete(q->lock);
        q->lock = NULL;
    }
#endif
    free(q->buffer);
    q->buffer = NULL;
    free(q);
}
