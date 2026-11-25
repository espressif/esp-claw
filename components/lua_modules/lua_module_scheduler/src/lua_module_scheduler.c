/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_scheduler.h"
#include <string.h>
#include "claw_lua_value.h"
#include "lauxlib.h"

#define SCHEDULER_INPUT_MAX_BYTES (16 * 1024)

typedef enum { OP_ADD, OP_UPDATE, OP_REMOVE, OP_ENABLE, OP_PAUSE, OP_RESUME, OP_TRIGGER, OP_RELOAD } scheduler_op_t;

static int scheduler_error(lua_State *L, esp_err_t err)
{
    return claw_lua_module_error(L, err == ESP_ERR_NOT_FOUND ? "not_found" :
                                 err == ESP_ERR_INVALID_STATE ? "busy" : err == ESP_ERR_INVALID_ARG ? "invalid_schedule" :
                                 err == ESP_ERR_INVALID_SIZE ? "too_large" : err == ESP_ERR_NO_MEM ? "no_memory" : "scheduler_failed", esp_err_to_name(err));
}

static const char *scheduler_id(lua_State *L)
{
    size_t length;
    luaL_checktype(L, 1, LUA_TSTRING);
    const char *id = luaL_checklstring(L, 1, &length);
    luaL_argcheck(L, length > 0 && length < CLAW_SCHEDULER_ID_LEN && length == strlen(id), 1, "invalid schedule id");
    return id;
}

static claw_scheduler_handle_t scheduler_handle(lua_State *L)
{
    return claw_service_ref_acquire(claw_lua_module_context(L, "scheduler"));
}

static void scheduler_release(lua_State *L)
{
    claw_service_ref_release(claw_lua_module_context(L, "scheduler"));
}

static int scheduler_read(lua_State *L, bool one)
{
    const char *id = one ? scheduler_id(L) : NULL;
    claw_scheduler_handle_t service = scheduler_handle(L);
    if (!service) {
        return claw_lua_module_error(L, "unavailable", "Scheduler service is disabled");
    }
    char *json = NULL;
    esp_err_t err = one ? claw_scheduler_get_state_json(service, id, &json) : claw_scheduler_list_json(service, &json);
    scheduler_release(L);
    if (err != ESP_OK) {
        return scheduler_error(L, err);
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int scheduler_get(lua_State *L)
{
    return scheduler_read(L, true);
}

static int scheduler_list(lua_State *L)
{
    return scheduler_read(L, false);
}

static int scheduler_change(lua_State *L, scheduler_op_t op)
{
    const char *id = NULL;
    claw_scheduler_item_t *item = NULL;
    bool enabled = false;
    if (op == OP_ADD || op == OP_UPDATE) {
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_pushcfunction(L, claw_lua_json_encode); lua_pushvalue(L, 1); lua_call(L, 1, 1);
        size_t length;
        const char *json = lua_tolstring(L, -1, &length);
        luaL_argcheck(L, length <= SCHEDULER_INPUT_MAX_BYTES, 1, "schedule exceeds input budget");
        item = lua_newuserdatauv(L, sizeof(*item), 0);
        esp_err_t err = claw_scheduler_parse_item_json_string(json, item);
        if (err != ESP_OK) {
            return scheduler_error(L, err);
        }
        id = item->id;
    } else if (op != OP_RELOAD) {
        id = scheduler_id(L);
    }
    if (op == OP_ENABLE) {
        luaL_checktype(L, 2, LUA_TBOOLEAN);
        enabled = lua_toboolean(L, 2);
    }
    // The receipt is allocated before persistence/publication to reduce post-effect failures.
    lua_createtable(L, 0, 2);
    if (id) {
        lua_pushstring(L, id);
        lua_setfield(L, -2, "id");
    }
    lua_pushstring(L, op == OP_TRIGGER ? "accepted" : op == OP_REMOVE ? "removed" : "saved");
    lua_setfield(L, -2, "status");
    if (claw_lua_runtime_stop_requested(L)) {
        return claw_lua_module_error(L, "cancelled", "Job was stopped before scheduler operation");
    }
    claw_scheduler_handle_t service = scheduler_handle(L);
    if (!service) {
        return claw_lua_module_error(L, "unavailable", "Scheduler service is disabled");
    }
    esp_err_t err;
    switch (op) {
    case OP_ADD: err = claw_scheduler_add(service, item); break;
    case OP_UPDATE: err = claw_scheduler_update(service, item); break;
    case OP_REMOVE: err = claw_scheduler_remove(service, id); break;
    case OP_ENABLE: err = claw_scheduler_enable(service, id, enabled); break;
    case OP_PAUSE: err = claw_scheduler_pause(service, id); break;
    case OP_RESUME: err = claw_scheduler_resume(service, id); break;
    case OP_TRIGGER: err = claw_scheduler_trigger_now(service, id); break;
    case OP_RELOAD: err = claw_scheduler_reload(service); break;
    default: err = ESP_ERR_INVALID_ARG; break;
    }
    scheduler_release(L);
    return err == ESP_OK ? 1 : scheduler_error(L, err);
}
#define OP_WRAPPER(name, op) static int scheduler_##name(lua_State *L) { return scheduler_change(L, op); }
OP_WRAPPER(add, OP_ADD) OP_WRAPPER(update, OP_UPDATE) OP_WRAPPER(remove, OP_REMOVE) OP_WRAPPER(enable, OP_ENABLE)
OP_WRAPPER(pause, OP_PAUSE) OP_WRAPPER(resume, OP_RESUME) OP_WRAPPER(trigger, OP_TRIGGER) OP_WRAPPER(reload, OP_RELOAD)
#undef OP_WRAPPER
static int scheduler_open(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"list", scheduler_list}, {"get", scheduler_get}, {"add", scheduler_add}, {"update", scheduler_update},
        {"remove", scheduler_remove}, {"enable", scheduler_enable}, {"pause", scheduler_pause}, {"resume", scheduler_resume},
        {"trigger", scheduler_trigger}, {"reload", scheduler_reload}, {NULL, NULL},
    };
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_scheduler_register(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t scheduler)
{
    return claw_lua_runtime_register_module(runtime, "scheduler", scheduler_open, scheduler, NULL);
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_scheduler_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_scheduler_desc = {.id = "scheduler", .install = install};
