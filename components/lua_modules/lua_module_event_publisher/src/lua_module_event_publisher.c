/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_event_publisher.h"
#include "claw_event_json.h"
#include "claw_json.h"
#include "claw_lua_value.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lauxlib.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static int publish(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushcfunction(L, claw_lua_json_encode);
    lua_pushvalue(L, 1);
    lua_call(L, 1, 1);
    size_t bytes;
    const char *json = lua_tolstring(L, -1, &bytes);
    luaL_argcheck(L, bytes <= 64 * 1024, 1, "event exceeds input budget");
    claw_event_router_handle_t h = claw_lua_module_context(L, "event_publisher");
    const claw_execution_context_t *host = claw_lua_runtime_context(L);
    if (!h || !host) {
        return claw_lua_module_error(L, "unavailable", "Router or host context is unavailable");
    }
    claw_event_t *event = lua_newuserdatauv(L, sizeof(*event), 0);
    // Allocate the receipt and its ID before the external side effect.
    char id[48];
    snprintf(id, sizeof(id), "lua-%016" PRIx64 "-%08" PRIx32, (uint64_t)esp_timer_get_time(), esp_random());
    lua_createtable(L, 0, 2);
    lua_pushliteral(L, "accepted");
    lua_setfield(L, -2, "status");
    lua_getfield(L, 1, "event_id");
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushstring(L, id);
    }
    size_t id_bytes;
    const char *explicit_id = luaL_checklstring(L, -1, &id_bytes);
    luaL_argcheck(L, id_bytes > 0 && id_bytes < sizeof(id) && id_bytes == strlen(explicit_id), 1, "invalid event_id");
    lua_setfield(L, -2, "event_id");
    if (claw_lua_runtime_stop_requested(L)) {
        return claw_lua_module_error(L, "cancelled", "Job stopped before event publication");
    }
    cJSON *root = claw_json_parse_bounded(json, bytes, 64 * 1024);
    esp_err_t err = claw_event_from_json(root, event);
    cJSON_Delete(root);
    if (err == ESP_OK) {
        if (!event->event_id[0]) {
            strcpy(event->event_id, id);
        }
        claw_execution_context_t ctx = *host;
        uint32_t remaining = claw_lua_runtime_remaining_ms(L, 10000);
        int64_t deadline = esp_timer_get_time() + (int64_t)remaining * 1000;
        if (!ctx.deadline_us || ctx.deadline_us > deadline) {
            ctx.deadline_us = deadline;
        }
        err = remaining ? claw_event_router_publish(h, event, &ctx) : ESP_ERR_TIMEOUT;
    }
    claw_event_free(event);
    if (err != ESP_OK) {
        return claw_lua_module_error(L,
                                     err == CLAW_LUA_ERR_BUSY     ? "busy"
                                     : err == ESP_ERR_INVALID_ARG ? "invalid_event"
                                     : err == ESP_ERR_TIMEOUT     ? "timeout"
                                     : "publish_failed",
                                     esp_err_to_name(err));
    }
    return 1;
}

int luaopen_event_publisher(lua_State *L)
{
    static const luaL_Reg functions[] = {{"publish", publish}, {NULL, NULL}};
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_event_publisher_register(claw_lua_runtime_handle_t runtime, claw_event_router_handle_t router)
{
    return claw_lua_runtime_register_module(runtime, "event_publisher", luaopen_event_publisher, router, NULL);
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_event_publisher_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_event_publisher_desc = {
    .id = "event_publisher", .install = install
};
