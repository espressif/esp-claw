/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_thread.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_module.h"
#include "esp_err.h"
#include "sdkconfig.h"
#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
#include <stdatomic.h>
#endif
#include "lauxlib.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define THREAD_SYNC_MAX_OBJECTS 32
#define THREAD_SYNC_NAME_MAX 32
#define THREAD_SYNC_QUEUE_DEPTH_DEFAULT 8
#define THREAD_SYNC_QUEUE_DEPTH_MAX 32
#define THREAD_SYNC_QUEUE_ITEM_SIZE_DEFAULT 256
#define THREAD_SYNC_QUEUE_ITEM_SIZE_MAX 4096
#define THREAD_SYNC_SEM_MAX_COUNT 255
#define THREAD_SYNC_WAIT_STEP_MS 50

typedef enum {
    THREAD_SYNC_TYPE_QUEUE = 0,
    THREAD_SYNC_TYPE_SEM,
    THREAD_SYNC_TYPE_LOCK,
} thread_sync_type_t;

typedef struct thread_sync_object {
    char *name;
    thread_sync_type_t type;
    union {
        QueueHandle_t queue;
        SemaphoreHandle_t sem;
        SemaphoreHandle_t mutex;
    } handle;
    size_t item_size;
#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
    atomic_uint send_allocations;
#endif
    uint32_t waiter_count;
    lua_State *lock_owner;
    char *principal;
    uint64_t session_id;
    struct thread_sync_object *next;
} thread_sync_object_t;

typedef struct {
    size_t len;
    uint8_t data[];
} thread_sync_queue_item_t;

typedef struct {
    thread_sync_object_t *objects;
    SemaphoreHandle_t lock;
    size_t object_count;
} thread_sync_registry_t;

static thread_sync_registry_t *thread_sync_registry(lua_State *L)
{
    return claw_lua_module_context(L, "thread");
}

static lua_State *thread_sync_owner(lua_State *L)
{
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    lua_State *owner = lua_tothread(L, -1);
    lua_pop(L, 1);
    return owner;
}

static void thread_sync_lock_registry(lua_State *L)
{
    xSemaphoreTake(thread_sync_registry(L)->lock, portMAX_DELAY);
}

static void thread_sync_unlock_registry(lua_State *L)
{
    xSemaphoreGive(thread_sync_registry(L)->lock);
}

static bool thread_sync_matches(lua_State *L, thread_sync_object_t *obj, const char *name)
{
    const claw_execution_context_t *context = claw_lua_runtime_context(L);
    return obj->session_id == context->session_id && !strcmp(obj->principal, context->principal) && !strcmp(obj->name, name);
}

static thread_sync_object_t *thread_sync_find_locked(lua_State *L, const char *name)
{
    for (thread_sync_object_t *obj = thread_sync_registry(L)->objects; obj; obj = obj->next) {
        if (thread_sync_matches(L, obj, name)) {
            return obj;
        }
    }
    return NULL;
}

static bool thread_sync_set_owner(lua_State *L, thread_sync_object_t *obj, const char *name)
{
    const claw_execution_context_t *context = claw_lua_runtime_context(L);
    obj->name = strdup(name);
    obj->principal = strdup(context->principal);
    obj->session_id = context->session_id;
    return obj->name && obj->principal;
}

static const char *thread_sync_check_name(lua_State *L, int index)
{
    size_t len = 0;
    const char *name = luaL_checklstring(L, index, &len);

    if (len == 0 || len > THREAD_SYNC_NAME_MAX) {
        luaL_error(L, "thread.sync: name length must be 1..%d", THREAD_SYNC_NAME_MAX);
    }

    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)name[i];
        if (!isalnum(ch) && ch != '_' && ch != '.' && ch != ':' && ch != '-') {
            luaL_error(L, "thread.sync: name contains invalid character");
        }
    }
    return name;
}

static uint32_t thread_sync_opt_uint(lua_State *L,
                                     int opts_idx,
                                     const char *field,
                                     uint32_t default_value,
                                     uint32_t min_value,
                                     uint32_t max_value)
{
    lua_Integer value = default_value;

    if (opts_idx > 0 && lua_istable(L, opts_idx)) {
        lua_getfield(L, opts_idx, field);
        if (!lua_isnil(L, -1)) {
            value = luaL_checkinteger(L, -1);
        }
        lua_pop(L, 1);
    }

    if (value < (lua_Integer)min_value || value > (lua_Integer)max_value) {
        luaL_error(L, "thread.sync: option '%s' must be %d..%d",
                   field, (int)min_value, (int)max_value);
    }
    return (uint32_t)value;
}

static int thread_sync_push_nil_error(lua_State *L, const char *error)
{
    lua_pushnil(L);
    lua_pushstring(L, error);
    return 2;
}

static int thread_sync_push_false_error(lua_State *L, const char *error)
{
    lua_pushboolean(L, false);
    lua_pushstring(L, error);
    return 2;
}

static thread_sync_object_t *thread_sync_acquire(lua_State *L,
                                                 const char *name,
                                                 thread_sync_type_t type)
{
    thread_sync_object_t *obj = NULL;

    thread_sync_lock_registry(L);
    obj = thread_sync_find_locked(L, name);
    if (!obj) {
        thread_sync_unlock_registry(L);
        return NULL;
    }
    if (obj->type != type) {
        thread_sync_unlock_registry(L);
        luaL_error(L, "thread.sync: object '%s' has a different type", name);
    }
    obj->waiter_count++;
    thread_sync_unlock_registry(L);
    return obj;
}

static void thread_sync_release(lua_State *L, thread_sync_object_t *obj)
{
    thread_sync_lock_registry(L);
    if (obj->waiter_count > 0) {
        obj->waiter_count--;
    }
    thread_sync_unlock_registry(L);
}

static size_t thread_sync_queue_storage_size(size_t item_size)
{
    return sizeof(thread_sync_queue_item_t) + item_size;
}

static TickType_t thread_sync_ms_to_ticks(uint32_t ms)
{
    return ms == 0 ? 0 : pdMS_TO_TICKS(ms);
}

static uint32_t thread_sync_timeout_arg(lua_State *L, int index)
{
    lua_Integer timeout = luaL_optinteger(L, index, 0);

    if (timeout < 0) {
        luaL_error(L, "thread.sync: timeout must be >= 0");
    }
    if ((uint64_t)timeout > UINT32_MAX) {
        luaL_error(L, "thread.sync: timeout is too large");
    }
    return (uint32_t)timeout;
}

static int thread_sync_queue_create(lua_State *L)
{
    const char *name = thread_sync_check_name(L, 1);
    int opts_idx = lua_gettop(L) >= 2 && !lua_isnil(L, 2) ? 2 : 0;
    uint32_t depth = 0;
    uint32_t item_size = 0;
    thread_sync_object_t *obj = NULL;
    size_t storage_size = 0;

    if (opts_idx && !lua_istable(L, opts_idx)) {
        return luaL_error(L, "thread.sync.queue_create: opts must be a table");
    }
    depth = thread_sync_opt_uint(L, opts_idx, "depth",
                                 THREAD_SYNC_QUEUE_DEPTH_DEFAULT,
                                 1, THREAD_SYNC_QUEUE_DEPTH_MAX);
    item_size = thread_sync_opt_uint(L, opts_idx, "item_size",
                                     THREAD_SYNC_QUEUE_ITEM_SIZE_DEFAULT,
                                     1, THREAD_SYNC_QUEUE_ITEM_SIZE_MAX);
    storage_size = thread_sync_queue_storage_size(item_size);

    obj = calloc(1, sizeof(*obj));
    if (!obj) {
        return thread_sync_push_nil_error(L, "no_mem");
    }
    bool owner_ok = thread_sync_set_owner(L, obj, name);
    obj->type = THREAD_SYNC_TYPE_QUEUE;
    obj->item_size = item_size;
#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
    atomic_init(&obj->send_allocations, 0);
#endif
    obj->handle.queue = xQueueCreate(depth, storage_size);
    if (!owner_ok || !obj->handle.queue) {
        if (obj->handle.queue) {
            vQueueDelete(obj->handle.queue);
        }
        free(obj->principal);
        free(obj->name);
        free(obj);
        return thread_sync_push_nil_error(L, "no_mem");
    }

    thread_sync_lock_registry(L);
    if (thread_sync_find_locked(L, name)) {
        thread_sync_unlock_registry(L);
        vQueueDelete(obj->handle.queue);
        free(obj->principal);
        free(obj->name);
        free(obj);
        return thread_sync_push_nil_error(L, "exists");
    }
    if (thread_sync_registry(L)->object_count >= THREAD_SYNC_MAX_OBJECTS) {
        thread_sync_unlock_registry(L);
        vQueueDelete(obj->handle.queue);
        free(obj->principal);
        free(obj->name);
        free(obj);
        return thread_sync_push_nil_error(L, "limit");
    }
    obj->next = thread_sync_registry(L)->objects;
    thread_sync_registry(L)->objects = obj;
    thread_sync_registry(L)->object_count++;
    thread_sync_unlock_registry(L);

    lua_pushboolean(L, true);
    return 1;
}

static int thread_sync_delete(lua_State *L, thread_sync_type_t type)
{
    const char *name = thread_sync_check_name(L, 1);
    thread_sync_object_t *obj = NULL;
    thread_sync_object_t **link = NULL;

    thread_sync_lock_registry(L);
    link = &thread_sync_registry(L)->objects;
    while (*link && !thread_sync_matches(L, *link, name)) {
        link = &(*link)->next;
    }
    obj = *link;
    if (!obj) {
        thread_sync_unlock_registry(L);
        return thread_sync_push_nil_error(L, "not_found");
    }
    if (obj->type != type) {
        thread_sync_unlock_registry(L);
        return luaL_error(L, "thread.sync: object '%s' has a different type", name);
    }
    if (obj->waiter_count > 0) {
        thread_sync_unlock_registry(L);
        return thread_sync_push_nil_error(L, "busy");
    }
    if (obj->type == THREAD_SYNC_TYPE_QUEUE && uxQueueMessagesWaiting(obj->handle.queue) > 0) {
        thread_sync_unlock_registry(L);
        return thread_sync_push_nil_error(L, "busy");
    }
    if (obj->type == THREAD_SYNC_TYPE_LOCK && obj->lock_owner) {
        thread_sync_unlock_registry(L);
        return thread_sync_push_nil_error(L, "busy");
    }

    *link = obj->next;
    thread_sync_registry(L)->object_count--;
    thread_sync_unlock_registry(L);

    if (obj->type == THREAD_SYNC_TYPE_QUEUE) {
        vQueueDelete(obj->handle.queue);
    } else if (obj->type == THREAD_SYNC_TYPE_SEM) {
        vSemaphoreDelete(obj->handle.sem);
    } else {
        vSemaphoreDelete(obj->handle.mutex);
    }
    free(obj->principal);
    free(obj->name);
    free(obj);

    lua_pushboolean(L, true);
    return 1;
}

static int thread_sync_queue_delete(lua_State *L)
{
    return thread_sync_delete(L, THREAD_SYNC_TYPE_QUEUE);
}

static int thread_sync_queue_send(lua_State *L)
{
    const char *name = thread_sync_check_name(L, 1);
    size_t len = 0;
    const char *data = NULL;
    uint32_t timeout_ms = thread_sync_timeout_arg(L, 3);
    thread_sync_object_t *obj = NULL;
    thread_sync_queue_item_t *item = NULL;
    size_t storage_size = 0;
    BaseType_t ok = pdFALSE;
    uint32_t waited_ms = 0;

    if (lua_type(L, 2) != LUA_TSTRING) {
        return luaL_error(L, "thread.sync.queue_send: value must be a string");
    }
    data = lua_tolstring(L, 2, &len);

    obj = thread_sync_acquire(L, name, THREAD_SYNC_TYPE_QUEUE);
    if (!obj) {
        return thread_sync_push_false_error(L, "not_found");
    }
    if (len > obj->item_size) {
        thread_sync_release(L, obj);
        return luaL_error(L, "thread.sync.queue_send: value exceeds item_size");
    }

    storage_size = thread_sync_queue_storage_size(obj->item_size);
    item = malloc(storage_size);
    if (!item) {
        thread_sync_release(L, obj);
        return thread_sync_push_false_error(L, "no_mem");
    }
    item->len = len;
#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
    atomic_fetch_add_explicit(&obj->send_allocations, 1, memory_order_relaxed);
#endif
    memcpy(item->data, data, len);

    do {
        uint32_t step_ms = 0;
        if (claw_lua_runtime_stop_requested(L)) {
            free(item);
            item = NULL;
            thread_sync_release(L, obj);
            claw_lua_runtime_check_interrupt(L);
            return thread_sync_push_false_error(L, "timeout");
        }
        if (timeout_ms > waited_ms) {
            uint32_t remaining = timeout_ms - waited_ms;
            step_ms = remaining > THREAD_SYNC_WAIT_STEP_MS ? THREAD_SYNC_WAIT_STEP_MS : remaining;
        }
        ok = xQueueSend(obj->handle.queue, item, thread_sync_ms_to_ticks(step_ms));
        if (ok == pdTRUE) {
            free(item);
            item = NULL;
            thread_sync_release(L, obj);
            lua_pushboolean(L, true);
            return 1;
        }
        waited_ms += step_ms;
    } while (timeout_ms > waited_ms);

    free(item);
    thread_sync_release(L, obj);
    claw_lua_runtime_check_interrupt(L);
    return thread_sync_push_false_error(L, "timeout");
}

#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
int thread_sync_benchmark_allocations(lua_State *L)
{
    const char *name = thread_sync_check_name(L, 1);
    thread_sync_object_t *queue = thread_sync_acquire(L, name, THREAD_SYNC_TYPE_QUEUE);
    if (!queue) {
        return thread_sync_push_nil_error(L, "not_found");
    }
    unsigned count = atomic_load_explicit(&queue->send_allocations, memory_order_relaxed);
    thread_sync_release(L, queue);
    lua_pushinteger(L, count);
    return 1;
}
#endif

static int thread_sync_queue_recv(lua_State *L)
{
    const char *name = thread_sync_check_name(L, 1);
    uint32_t timeout_ms = thread_sync_timeout_arg(L, 2);
    static const char scratch_key;
    if (!timeout_ms) {
        thread_sync_object_t *probe = thread_sync_acquire(L, name, THREAD_SYNC_TYPE_QUEUE);
        if (!probe) {
            return thread_sync_push_nil_error(L, "not_found");
        }
        bool empty = !uxQueueMessagesWaiting(probe->handle.queue);
        thread_sync_release(L, probe);
        if (empty) {
            claw_lua_runtime_check_interrupt(L);
            return thread_sync_push_nil_error(L, "timeout");
        }
    }
    // Allocate before pinning the native queue so Lua OOM cannot strand a waiter.
    lua_rawgetp(L, LUA_REGISTRYINDEX, &scratch_key);
    thread_sync_queue_item_t *item = lua_touserdata(L, -1);
    if (!item) {
        lua_pop(L, 1);
        item = lua_newuserdatauv(L, thread_sync_queue_storage_size(THREAD_SYNC_QUEUE_ITEM_SIZE_MAX), 0);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &scratch_key);
    }
    thread_sync_object_t *obj = thread_sync_acquire(L, name, THREAD_SYNC_TYPE_QUEUE);
    BaseType_t ok = pdFALSE;
    uint32_t waited_ms = 0;

    if (!obj) {
        return thread_sync_push_nil_error(L, "not_found");
    }

    do {
        uint32_t step_ms = 0;
        if (claw_lua_runtime_stop_requested(L)) {
            thread_sync_release(L, obj);
            claw_lua_runtime_check_interrupt(L);
            return thread_sync_push_nil_error(L, "timeout");
        }
        if (timeout_ms > waited_ms) {
            uint32_t remaining = timeout_ms - waited_ms;
            step_ms = remaining > THREAD_SYNC_WAIT_STEP_MS ? THREAD_SYNC_WAIT_STEP_MS : remaining;
        }
        ok = xQueueReceive(obj->handle.queue, item, thread_sync_ms_to_ticks(step_ms));
        if (ok == pdTRUE) {
            thread_sync_release(L, obj);
            lua_pushlstring(L, (const char *)item->data, item->len);
            return 1;
        }
        waited_ms += step_ms;
    } while (timeout_ms > waited_ms);

    thread_sync_release(L, obj);
    claw_lua_runtime_check_interrupt(L);
    return thread_sync_push_nil_error(L, "timeout");
}

static int thread_sync_sem_create(lua_State *L)
{
    const char *name = thread_sync_check_name(L, 1);
    int opts_idx = lua_gettop(L) >= 2 && !lua_isnil(L, 2) ? 2 : 0;
    uint32_t max = 0;
    uint32_t initial = 0;
    thread_sync_object_t *obj = NULL;

    if (opts_idx && !lua_istable(L, opts_idx)) {
        return luaL_error(L, "thread.sync.sem_create: opts must be a table");
    }
    max = thread_sync_opt_uint(L, opts_idx, "max", 1, 1, THREAD_SYNC_SEM_MAX_COUNT);
    initial = thread_sync_opt_uint(L, opts_idx, "initial", 0, 0, max);

    obj = calloc(1, sizeof(*obj));
    if (!obj) {
        return thread_sync_push_nil_error(L, "no_mem");
    }
    bool owner_ok = thread_sync_set_owner(L, obj, name);
    obj->type = THREAD_SYNC_TYPE_SEM;
    obj->handle.sem = xSemaphoreCreateCounting(max, initial);
    if (!owner_ok || !obj->handle.sem) {
        if (obj->handle.sem) {
            vSemaphoreDelete(obj->handle.sem);
        }
        free(obj->principal);
        free(obj->name);
        free(obj);
        return thread_sync_push_nil_error(L, "no_mem");
    }

    thread_sync_lock_registry(L);
    if (thread_sync_find_locked(L, name)) {
        thread_sync_unlock_registry(L);
        vSemaphoreDelete(obj->handle.sem);
        free(obj->principal);
        free(obj->name);
        free(obj);
        return thread_sync_push_nil_error(L, "exists");
    }
    if (thread_sync_registry(L)->object_count >= THREAD_SYNC_MAX_OBJECTS) {
        thread_sync_unlock_registry(L);
        vSemaphoreDelete(obj->handle.sem);
        free(obj->principal);
        free(obj->name);
        free(obj);
        return thread_sync_push_nil_error(L, "limit");
    }
    obj->next = thread_sync_registry(L)->objects;
    thread_sync_registry(L)->objects = obj;
    thread_sync_registry(L)->object_count++;
    thread_sync_unlock_registry(L);

    lua_pushboolean(L, true);
    return 1;
}

static int thread_sync_sem_delete(lua_State *L)
{
    return thread_sync_delete(L, THREAD_SYNC_TYPE_SEM);
}

static int thread_sync_sem_give(lua_State *L)
{
    const char *name = thread_sync_check_name(L, 1);
    thread_sync_object_t *obj = thread_sync_acquire(L, name, THREAD_SYNC_TYPE_SEM);
    BaseType_t ok = pdFALSE;

    if (!obj) {
        return thread_sync_push_false_error(L, "not_found");
    }
    ok = xSemaphoreGive(obj->handle.sem);
    thread_sync_release(L, obj);
    if (ok != pdTRUE) {
        return thread_sync_push_false_error(L, "full");
    }
    lua_pushboolean(L, true);
    return 1;
}

static int thread_sync_take_common(lua_State *L, thread_sync_type_t type)
{
    const char *name = thread_sync_check_name(L, 1);
    uint32_t timeout_ms = thread_sync_timeout_arg(L, 2);
    thread_sync_object_t *obj = thread_sync_acquire(L, name, type);
    SemaphoreHandle_t handle = NULL;
    BaseType_t ok = pdFALSE;
    uint32_t waited_ms = 0;

    if (!obj) {
        return thread_sync_push_false_error(L, "not_found");
    }
    handle = type == THREAD_SYNC_TYPE_SEM ? obj->handle.sem : obj->handle.mutex;

    do {
        uint32_t step_ms = 0;
        if (claw_lua_runtime_stop_requested(L)) {
            thread_sync_release(L, obj);
            claw_lua_runtime_check_interrupt(L);
            return thread_sync_push_false_error(L, "timeout");
        }
        if (timeout_ms > waited_ms) {
            uint32_t remaining = timeout_ms - waited_ms;
            step_ms = remaining > THREAD_SYNC_WAIT_STEP_MS ? THREAD_SYNC_WAIT_STEP_MS : remaining;
        }
        ok = xSemaphoreTake(handle, thread_sync_ms_to_ticks(step_ms));
        if (ok == pdTRUE) {
            if (type == THREAD_SYNC_TYPE_LOCK) {
                thread_sync_lock_registry(L);
                obj->lock_owner = thread_sync_owner(L);
                thread_sync_unlock_registry(L);
            }
            thread_sync_release(L, obj);
            lua_pushboolean(L, true);
            return 1;
        }
        waited_ms += step_ms;
    } while (timeout_ms > waited_ms);

    thread_sync_release(L, obj);
    claw_lua_runtime_check_interrupt(L);
    return thread_sync_push_false_error(L, "timeout");
}

static int thread_sync_sem_take(lua_State *L)
{
    return thread_sync_take_common(L, THREAD_SYNC_TYPE_SEM);
}

static int thread_sync_lock_create(lua_State *L)
{
    const char *name = thread_sync_check_name(L, 1);
    thread_sync_object_t *obj = calloc(1, sizeof(*obj));

    if (!obj) {
        return thread_sync_push_nil_error(L, "no_mem");
    }
    bool owner_ok = thread_sync_set_owner(L, obj, name);
    obj->type = THREAD_SYNC_TYPE_LOCK;
    obj->handle.mutex = xSemaphoreCreateMutex();
    if (!owner_ok || !obj->handle.mutex) {
        if (obj->handle.mutex) {
            vSemaphoreDelete(obj->handle.mutex);
        }
        free(obj->principal);
        free(obj->name);
        free(obj);
        return thread_sync_push_nil_error(L, "no_mem");
    }

    thread_sync_lock_registry(L);
    if (thread_sync_find_locked(L, name)) {
        thread_sync_unlock_registry(L);
        vSemaphoreDelete(obj->handle.mutex);
        free(obj->principal);
        free(obj->name);
        free(obj);
        return thread_sync_push_nil_error(L, "exists");
    }
    if (thread_sync_registry(L)->object_count >= THREAD_SYNC_MAX_OBJECTS) {
        thread_sync_unlock_registry(L);
        vSemaphoreDelete(obj->handle.mutex);
        free(obj->principal);
        free(obj->name);
        free(obj);
        return thread_sync_push_nil_error(L, "limit");
    }
    obj->next = thread_sync_registry(L)->objects;
    thread_sync_registry(L)->objects = obj;
    thread_sync_registry(L)->object_count++;
    thread_sync_unlock_registry(L);

    lua_pushboolean(L, true);
    return 1;
}

static int thread_sync_lock_delete(lua_State *L)
{
    return thread_sync_delete(L, THREAD_SYNC_TYPE_LOCK);
}

static int thread_sync_lock_take(lua_State *L)
{
    return thread_sync_take_common(L, THREAD_SYNC_TYPE_LOCK);
}

static int thread_sync_unlock(lua_State *L)
{
    const char *name = thread_sync_check_name(L, 1);
    thread_sync_object_t *obj = thread_sync_acquire(L, name, THREAD_SYNC_TYPE_LOCK);
    lua_State *current = thread_sync_owner(L);
    BaseType_t ok = pdFALSE;

    if (!obj) {
        return thread_sync_push_false_error(L, "not_found");
    }

    thread_sync_lock_registry(L);
    if (obj->lock_owner != current) {
        thread_sync_unlock_registry(L);
        thread_sync_release(L, obj);
        return thread_sync_push_false_error(L, "not_owner");
    }
    obj->lock_owner = NULL;
    thread_sync_unlock_registry(L);

    ok = xSemaphoreGive(obj->handle.mutex);
    thread_sync_release(L, obj);
    if (ok != pdTRUE) {
        return thread_sync_push_false_error(L, "unlock_failed");
    }
    lua_pushboolean(L, true);
    return 1;
}

int lua_module_thread_push_sync(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"queue_create", thread_sync_queue_create},
        {"queue_send", thread_sync_queue_send},
        {"queue_recv", thread_sync_queue_recv},
        {"queue_delete", thread_sync_queue_delete},
        {"sem_create", thread_sync_sem_create},
        {"sem_give", thread_sync_sem_give},
        {"sem_take", thread_sync_sem_take},
        {"sem_delete", thread_sync_sem_delete},
        {"lock_create", thread_sync_lock_create},
        {"lock", thread_sync_lock_take},
        {"unlock", thread_sync_unlock},
        {"lock_delete", thread_sync_lock_delete},
        {NULL, NULL},
    };

    lua_newtable(L);
    luaL_setfuncs(L, funcs, 0);
    return 1;
}

void thread_sync_cleanup(lua_State *L)
{
    thread_sync_registry_t *registry = thread_sync_registry(L);
    if (!registry) {
        return;
    }
    thread_sync_lock_registry(L);
    for (thread_sync_object_t *obj = registry->objects; obj; obj = obj->next) {
        if (obj->type == THREAD_SYNC_TYPE_LOCK && obj->lock_owner == L) {
            obj->lock_owner = NULL;
            xSemaphoreGive(obj->handle.mutex);
        }
    }
    thread_sync_unlock_registry(L);
}

void thread_sync_destroy(void *ctx)
{
    thread_sync_registry_t *registry = ctx;
    if (!registry) {
        return;
    }
    while (registry->objects) {
        thread_sync_object_t *obj = registry->objects;
        registry->objects = obj->next;
        if (obj->type == THREAD_SYNC_TYPE_QUEUE) {
            vQueueDelete(obj->handle.queue);
        } else if (obj->type == THREAD_SYNC_TYPE_SEM) {
            vSemaphoreDelete(obj->handle.sem);
        } else {
            vSemaphoreDelete(obj->handle.mutex);
        }
        free(obj->principal); free(obj->name); free(obj);
    }
    vSemaphoreDelete(registry->lock);
    free(registry);
}

esp_err_t thread_sync_create(void **out)
{
    *out = NULL;
    thread_sync_registry_t *registry = calloc(1, sizeof(*registry));
    if (!registry) {
        return ESP_ERR_NO_MEM;
    }
    registry->lock = xSemaphoreCreateMutex();
    if (!registry->lock) {
        free(registry);
        return ESP_ERR_NO_MEM;
    }
    *out = registry;
    return ESP_OK;
}
