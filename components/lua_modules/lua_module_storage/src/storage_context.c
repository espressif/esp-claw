/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "storage_text.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lauxlib.h"

#define STORAGE_LOCK_MT "storage.operation_lock"
#define STORAGE_LOCK_POLL_MS 10
struct storage_context_t {
    pthread_mutex_t mutex;
    uint32_t epoch, generation;
};
typedef struct {
    storage_context_handle_t context;
    bool locked;
} storage_lock_t;

storage_context_handle_t storage_context_create(void)
{
    storage_context_handle_t context = calloc(1, sizeof(*context));
    if (!context) {
        return NULL;
    }
    pthread_mutexattr_t attributes;
    if (pthread_mutexattr_init(&attributes)) {
        free(context);
        return NULL;
    }
    /* Lua finalizers can reenter storage on the same job thread. */
    int error = pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    if (!error) {
        error = pthread_mutex_init(&context->mutex, &attributes);
    }
    pthread_mutexattr_destroy(&attributes);
    if (error) {
        free(context);
        return NULL;
    }
    context->epoch = esp_random() & INT32_MAX;
    return context;
}

void storage_context_delete(void *pointer)
{
    storage_context_handle_t context = pointer;
    if (context) {
        pthread_mutex_destroy(&context->mutex);
        free(context);
    }
}

static int storage_unlock(lua_State *L)
{
    storage_lock_t *guard = lua_touserdata(L, 1);
    if (guard->locked) {
        guard->locked = false;
        pthread_mutex_unlock(&guard->context->mutex);
    }
    return 0;
}

static int storage_locked(lua_State *L)
{
    /* Keep absent optional arguments nil even when resource guards are pushed. */
    if (lua_gettop(L) < 3) {
        lua_settop(L, 3);
    }
    int arguments = lua_gettop(L);
    storage_context_handle_t context = claw_lua_module_context(L, "storage");
    if (!context) {
        return luaL_error(L, "storage is not registered with a managed runtime");
    }
    if (luaL_newmetatable(L, STORAGE_LOCK_MT)) {
        lua_pushcfunction(L, storage_unlock);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, storage_unlock);
        lua_setfield(L, -2, "__close");
    }
    storage_lock_t *guard = lua_newuserdata(L, sizeof(*guard));
    *guard = (storage_lock_t) {
        .context = context
    };
    lua_pushvalue(L, -2);
    lua_setmetatable(L, -2);
    lua_remove(L, -2);
    int guard_index = lua_gettop(L);
    lua_toclose(L, guard_index);
    int error;
    while ((error = pthread_mutex_trylock(&context->mutex)) == EBUSY) {
        if (claw_lua_runtime_stop_requested(L)) {
            return storage_text_error(L, "cancelled", "storage lock wait cancelled");
        }
        vTaskDelay(pdMS_TO_TICKS(STORAGE_LOCK_POLL_MS));
    }
    if (error) {
        return storage_text_error(L, "lock_failed", "cannot lock storage instance");
    }
    guard->locked = true;
    lua_pushvalue(L, lua_upvalueindex(1));
    for (int i = 1; i <= arguments; ++i) {
        lua_pushvalue(L, i);
    }
    lua_call(L, arguments, LUA_MULTRET);
    return lua_gettop(L) - guard_index;
}

void storage_register_locked(lua_State *L, const char *name, lua_CFunction function)
{
    lua_pushcfunction(L, function);
    lua_pushcclosure(L, storage_locked, 1);
    lua_setfield(L, -2, name);
}

uint32_t storage_context_generation(lua_State *L)
{
    return ((storage_context_handle_t)claw_lua_module_context(L, "storage"))->generation;
}

uint32_t storage_context_epoch(lua_State *L)
{
    return ((storage_context_handle_t)claw_lua_module_context(L, "storage"))->epoch;
}

void storage_context_changed(lua_State *L)
{
    storage_context_handle_t c = claw_lua_module_context(L, "storage");
    c->generation = (c->generation + 1) & INT32_MAX;
    if (!c->generation) {
        c->epoch = (c->epoch + 1) & INT32_MAX;
    }
}
