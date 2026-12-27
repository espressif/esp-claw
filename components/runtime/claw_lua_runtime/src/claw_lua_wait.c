/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Unified blocking primitive, waker, cancellation scope tree, cleanup guards, and Lua wait library.
#include "claw_lua_internal.h"
#include <limits.h>
#include <stdlib.h>
#include "esp_timer.h"
#include "lauxlib.h"
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_heap_caps.h"
#else
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif
#endif

struct claw_lua_waker_t {
    atomic_uint refs;
    SemaphoreHandle_t sem;
};

struct claw_lua_scope_t {
    atomic_uint refs;
    atomic_bool cancelled;
    SemaphoreHandle_t tree_lock;
    claw_lua_waker_handle_t waker;
    claw_lua_scope_handle_t parent;
    claw_lua_scope_handle_t first_child;
    claw_lua_scope_handle_t prev_sibling;
    claw_lua_scope_handle_t next_sibling;
};

static const char s_wait_adapter_key = 0;

claw_lua_waker_handle_t claw_lua_waker_create(void)
{
#ifdef ESP_PLATFORM
    claw_lua_waker_handle_t waker = heap_caps_calloc(1, sizeof(*waker), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    claw_lua_waker_handle_t waker = calloc(1, sizeof(*waker));
#endif
    if (!waker) {
        return NULL;
    }
    waker->sem = xSemaphoreCreateCounting(1, 0);
    if (!waker->sem) {
        free(waker);
        waker = NULL;
        return NULL;
    }
    atomic_init(&waker->refs, 1);
    return waker;
}

void claw_lua_waker_retain(claw_lua_waker_handle_t waker)
{
    if (waker) {
        atomic_fetch_add(&waker->refs, 1);
    }
}

void claw_lua_waker_release(claw_lua_waker_handle_t waker)
{
    if (waker && atomic_fetch_sub(&waker->refs, 1) == 1) {
        vSemaphoreDelete(waker->sem);
        free(waker);
    }
}

void claw_lua_waker_wake(claw_lua_waker_handle_t waker)
{
    if (waker) {
        (void)xSemaphoreGive(waker->sem);
    }
}

bool IRAM_ATTR claw_lua_waker_wake_from_isr(claw_lua_waker_handle_t waker)
{
    if (!waker) {
        return false;
    }
#ifdef ESP_PLATFORM
    BaseType_t woken = pdFALSE;
    (void)xSemaphoreGiveFromISR(waker->sem, &woken);
    return woken == pdTRUE;
#else
    (void)xSemaphoreGive(waker->sem);
    return false;
#endif
}

bool claw_lua_waker_sleep_until(claw_lua_waker_handle_t waker, int64_t deadline_us)
{
    if (!waker) {
        return false;
    }
    TickType_t wait = portMAX_DELAY;
    if (deadline_us > 0) {
        int64_t left = deadline_us - esp_timer_get_time();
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
    return xSemaphoreTake(waker->sem, wait) == pdTRUE || (deadline_us > 0 && esp_timer_get_time() < deadline_us);
}

claw_lua_scope_handle_t claw_lua_scope_create(SemaphoreHandle_t tree_lock, claw_lua_scope_handle_t parent)
{
    if (!tree_lock) {
        return NULL;
    }
    claw_lua_scope_handle_t scope = calloc(1, sizeof(*scope));
    if (!scope) {
        return NULL;
    }
    scope->waker = claw_lua_waker_create();
    if (!scope->waker) {
        free(scope);
        return NULL;
    }
    atomic_init(&scope->refs, 1);
    atomic_init(&scope->cancelled, false);
    scope->tree_lock = tree_lock;
    if (parent) {
        atomic_fetch_add(&parent->refs, 1);
        scope->parent = parent;
        xSemaphoreTake(tree_lock, portMAX_DELAY);
        scope->next_sibling = parent->first_child;
        if (parent->first_child) {
            parent->first_child->prev_sibling = scope;
        }
        parent->first_child = scope;
        if (atomic_load(&parent->cancelled)) {
            atomic_store(&scope->cancelled, true);
            claw_lua_waker_wake(scope->waker);
        }
        xSemaphoreGive(tree_lock);
    }
    return scope;
}

void claw_lua_scope_release(claw_lua_scope_handle_t scope)
{
    while (scope && atomic_fetch_sub(&scope->refs, 1) == 1) {
        claw_lua_scope_handle_t parent = NULL;
        if (scope->parent) {
            xSemaphoreTake(scope->tree_lock, portMAX_DELAY);
            parent = scope->parent;
            if (scope->prev_sibling) {
                scope->prev_sibling->next_sibling = scope->next_sibling;
            } else if (parent->first_child == scope) {
                parent->first_child = scope->next_sibling;
            }
            if (scope->next_sibling) {
                scope->next_sibling->prev_sibling = scope->prev_sibling;
            }
            scope->parent = NULL;
            scope->prev_sibling = NULL;
            scope->next_sibling = NULL;
            xSemaphoreGive(scope->tree_lock);
        }
        claw_lua_waker_release(scope->waker);
        free(scope);
        scope = parent;
    }
}

static void scope_cancel_subtree_locked(claw_lua_scope_handle_t scope)
{
    atomic_store(&scope->cancelled, true);
    claw_lua_waker_wake(scope->waker);
    for (claw_lua_scope_handle_t child = scope->first_child; child; child = child->next_sibling) {
        scope_cancel_subtree_locked(child);
    }
}

void claw_lua_scope_cancel(claw_lua_scope_handle_t scope)
{
    if (!scope) {
        return;
    }
    xSemaphoreTake(scope->tree_lock, portMAX_DELAY);
    scope_cancel_subtree_locked(scope);
    xSemaphoreGive(scope->tree_lock);
}

bool claw_lua_scope_cancelled(claw_lua_scope_handle_t scope)
{
    return scope && atomic_load(&scope->cancelled);
}

claw_lua_waker_handle_t claw_lua_scope_waker(claw_lua_scope_handle_t scope)
{
    return scope ? scope->waker : NULL;
}

static claw_lua_wait_result_t wait_core(lua_State *L, const claw_lua_wait_source_t *sources, size_t count,
                                        int64_t call_deadline_us, bool poll_only, bool raise_on_stop,
                                        size_t *out_index)
{
    const claw_lua_vm_call_t *call = L ? claw_lua_vm_call(L) : NULL;
    if (!call || !call->scope || claw_lua_vm_cleaning(L)) {
        return CLAW_LUA_WAIT_STOPPED;
    }
    if (count > CLAW_LUA_WAIT_MAX_SOURCES || (count > 0 && !sources)) {
        if (raise_on_stop) {
            luaL_error(L, "invalid wait sources (count %d, max %d)", (int)count, CLAW_LUA_WAIT_MAX_SOURCES);
        }
        return CLAW_LUA_WAIT_TIMEOUT;
    }
    claw_lua_waker_handle_t waker = claw_lua_scope_waker(call->scope);
    claw_lua_wait_node_t nodes[CLAW_LUA_WAIT_MAX_SOURCES];
    for (size_t i = 0; i < count; ++i) {
        nodes[i].waker = waker;
        nodes[i].next = NULL;
        if (sources[i].ops && sources[i].ops->bind) {
            sources[i].ops->bind(sources[i].ctx, &nodes[i]);
        }
    }
    claw_lua_wait_result_t result = CLAW_LUA_WAIT_TIMEOUT;
    size_t ready_index = 0;
    for (;;) {
        if (claw_lua_runtime_stop_requested(L)) {
            result = CLAW_LUA_WAIT_STOPPED;
            break;
        }
        bool found = false;
        for (size_t i = 0; i < count; ++i) {
            if (sources[i].ops && sources[i].ops->ready && sources[i].ops->ready(sources[i].ctx)) {
                ready_index = i;
                found = true;
                break;
            }
        }
        if (found) {
            result = CLAW_LUA_WAIT_READY;
            break;
        }
        int64_t now = esp_timer_get_time();
        if (poll_only || (call_deadline_us > 0 && now >= call_deadline_us)) {
            result = CLAW_LUA_WAIT_TIMEOUT;
            break;
        }
        int64_t sleep_deadline = call_deadline_us;
        if (call->deadline_us > 0 && (!sleep_deadline || call->deadline_us < sleep_deadline)) {
            sleep_deadline = call->deadline_us;
        }
        for (size_t i = 0; i < count; ++i) {
            if (sources[i].ops && sources[i].ops->next_deadline_us) {
                int64_t d = sources[i].ops->next_deadline_us(sources[i].ctx);
                if (d > 0 && (!sleep_deadline || d < sleep_deadline)) {
                    sleep_deadline = d;
                }
            }
        }
        (void)claw_lua_waker_sleep_until(waker, sleep_deadline);
    }
    for (size_t i = 0; i < count; ++i) {
        if (sources[i].ops && sources[i].ops->unbind) {
            sources[i].ops->unbind(sources[i].ctx, &nodes[i]);
        }
    }
    if (result == CLAW_LUA_WAIT_READY && out_index) {
        *out_index = ready_index;
    }
    if (result == CLAW_LUA_WAIT_STOPPED && raise_on_stop) {
        claw_lua_runtime_check_interrupt(L);
    }
    return result;
}

static claw_lua_wait_result_t wait_timeout(lua_State *L, const claw_lua_wait_source_t *sources, size_t count,
                                           uint32_t timeout_ms, bool raise_on_stop, size_t *index)
{
    bool poll_only = timeout_ms == 0;
    int64_t call_deadline = 0;
    if (!poll_only && timeout_ms != CLAW_LUA_WAIT_INFINITE) {
        call_deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    }
    return wait_core(L, sources, count, call_deadline, poll_only, raise_on_stop, index);
}

claw_lua_wait_result_t claw_lua_wait_any(lua_State *L, const claw_lua_wait_source_t *sources,
                                         size_t count, uint32_t timeout_ms, size_t *index)
{
    return wait_timeout(L, sources, count, timeout_ms, true, index);
}

claw_lua_wait_result_t claw_lua_wait_any_try(lua_State *L, const claw_lua_wait_source_t *sources,
                                             size_t count, uint32_t timeout_ms, size_t *index)
{
    return wait_timeout(L, sources, count, timeout_ms, false, index);
}

claw_lua_wait_result_t claw_lua_wait_any_until(lua_State *L, const claw_lua_wait_source_t *sources,
                                               size_t count, int64_t deadline_us, size_t *index)
{
    int64_t effective = deadline_us < 0 ? 1 : deadline_us;
    return wait_core(L, sources, count, effective, false, true, index);
}

claw_lua_wait_result_t claw_lua_wait_any_until_try(lua_State *L, const claw_lua_wait_source_t *sources,
                                                   size_t count, int64_t deadline_us, size_t *index)
{
    int64_t effective = deadline_us < 0 ? 1 : deadline_us;
    return wait_core(L, sources, count, effective, false, false, index);
}

claw_lua_wait_result_t claw_lua_wait_one(lua_State *L, const claw_lua_wait_source_t *source, uint32_t timeout_ms)
{
    return claw_lua_wait_any(L, source, source ? 1 : 0, timeout_ms, NULL);
}

claw_lua_wait_result_t claw_lua_wait_one_try(lua_State *L, const claw_lua_wait_source_t *source, uint32_t timeout_ms)
{
    return claw_lua_wait_any_try(L, source, source ? 1 : 0, timeout_ms, NULL);
}

void claw_lua_sleep_ms(lua_State *L, uint32_t ms)
{
    (void)claw_lua_wait_any(L, NULL, 0, ms, NULL);
}

void claw_lua_sleep_until(lua_State *L, int64_t deadline_us)
{
    (void)claw_lua_wait_any_until(L, NULL, 0, deadline_us <= 0 ? 1 : deadline_us, NULL);
}

void claw_lua_guard_attach(lua_State *L, claw_lua_guard_t *guard,
                           const char *kind, void (*release)(claw_lua_guard_t *guard))
{
    if (!L || !guard || !release || claw_lua_vm_cleaning(L)) {
        return;
    }
    claw_lua_guard_t *head = claw_lua_vm_guard_head(L);
    if (!head) {
        return;
    }
    if (guard->attached) {
        claw_lua_guard_detach(guard);
    }
    guard->release = release;
    guard->kind = kind;
    guard->prev = head;
    guard->next = head->next;
    head->next->prev = guard;
    head->next = guard;
    guard->attached = true;
}

void claw_lua_guard_detach(claw_lua_guard_t *guard)
{
    if (!guard || !guard->attached) {
        return;
    }
    guard->prev->next = guard->next;
    guard->next->prev = guard->prev;
    guard->prev = NULL;
    guard->next = NULL;
    guard->attached = false;
}

void claw_lua_wait_register_metatable(lua_State *L, int mt_index, const claw_lua_wait_adapter_t *adapter)
{
    if (!L || !adapter || !adapter->get_source) {
        return;
    }
    int abs_mt = lua_absindex(L, mt_index);
    lua_pushlightuserdata(L, (void *)adapter);
    lua_rawsetp(L, abs_mt, &s_wait_adapter_key);
}

static bool wait_extract_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    if (lua_type(L, index) != LUA_TUSERDATA) {
        return false;
    }
    if (!lua_getmetatable(L, index)) {
        return false;
    }
    lua_rawgetp(L, -1, &s_wait_adapter_key);
    const claw_lua_wait_adapter_t *adapter = lua_touserdata(L, -1);
    lua_pop(L, 2);
    if (!adapter || !adapter->get_source) {
        return false;
    }
    return adapter->get_source(L, index, out) && out->ops && out->ops->ready;
}

static int lua_wait_any(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    size_t count = lua_rawlen(L, 1);
    luaL_argcheck(L, count <= CLAW_LUA_WAIT_MAX_SOURCES, 1, "too many wait sources");
    uint32_t timeout_ms = CLAW_LUA_WAIT_INFINITE;
    if (!lua_isnoneornil(L, 2)) {
        lua_Integer ms = luaL_checkinteger(L, 2);
        luaL_argcheck(L, ms >= -1 && ms <= INT32_MAX, 2, "invalid timeout");
        timeout_ms = ms < 0 ? CLAW_LUA_WAIT_INFINITE : (uint32_t)ms;
    }
    claw_lua_wait_source_t sources[CLAW_LUA_WAIT_MAX_SOURCES];
    for (size_t i = 0; i < count; ++i) {
        lua_rawgeti(L, 1, (lua_Integer)(i + 1));
        bool ok = wait_extract_source(L, -1, &sources[i]);
        lua_pop(L, 1);
        if (!ok) {
            return luaL_argerror(L, 1, "element is not a wait source");
        }
    }
    claw_lua_wait_result_t res = claw_lua_wait_any(L, sources, count, timeout_ms, NULL);
    lua_newtable(L);
    int ready = lua_gettop(L);
    if (res == CLAW_LUA_WAIT_READY) {
        for (size_t i = 0; i < count; ++i) {
            if (sources[i].ops->ready(sources[i].ctx)) {
                lua_rawgeti(L, 1, (lua_Integer)(i + 1));
                lua_pushboolean(L, true);
                lua_rawset(L, ready);
            }
        }
    }
    return 1;
}

int claw_lua_wait_open(lua_State *L)
{
    static const luaL_Reg api[] = {
        {"any", lua_wait_any},
        {NULL, NULL},
    };
    luaL_newlib(L, api);
    return 1;
}
