/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_router.h"
#include "router_internal.h"
#include "claw_lua_value.h"
#include "lauxlib.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

typedef enum {
    RULE_LIST,
    RULE_GET,
    RULE_ADD,
    RULE_INSERT_BEFORE,
    RULE_UPDATE,
    RULE_REMOVE,
    RULE_RELOAD,
    RULE_SNAPSHOT,
    RULE_REPLACE,
    ROUTER_STATS,
    EVENT_CANCEL,
    EVENT_PURGE,
    ROUTER_LAST,
    EVENT_RESULT
} operation_t;

static int push_error(lua_State *L, esp_err_t err, const router_rule_error_t *detail)
{
    const char *code = err == ESP_ERR_NOT_FINISHED    ? "pending"
                       : err == ESP_ERR_NOT_FOUND       ? "not_found"
                       : err == ESP_ERR_INVALID_ARG     ? "invalid_rule"
                       : err == ESP_ERR_INVALID_SIZE    ? "too_large"
                       : err == ESP_ERR_INVALID_STATE   ? "conflict"
                       : err == ESP_ERR_NO_MEM          ? "no_memory"
                       : "router_failed";
    const char *message = detail && detail->message[0] ? detail->message : esp_err_to_name(err);
    int count = claw_lua_module_error(L, code, message);
    if (detail && detail->field[0]) {
        lua_pushstring(L, detail->field);
        lua_setfield(L, -2, "field");
    }
    return count;
}

static int error(lua_State *L, esp_err_t err)
{
    return push_error(L, err, NULL);
}

static const char *string(lua_State *L, int index, size_t max, bool optional)
{
    if (optional && lua_isnoneornil(L, index)) {
        return NULL;
    }
    size_t size;
    luaL_checktype(L, index, LUA_TSTRING);
    const char *value = luaL_checklstring(L, index, &size);
    luaL_argcheck(L, size && size <= max && strlen(value) == size, index, "invalid string length");
    return value;
}

static int call(lua_State *L, operation_t op)
{
    const char *value = NULL, *source = NULL;
    const char *before_rule_id = NULL;
    uint64_t revision = 0;
    if (op == RULE_REPLACE) {
        const char *text = string(L, 2, 20, false);
        for (const char *p = text; *p; p++) {
            luaL_argcheck(L, *p >= '0' && *p <= '9' && revision <= (UINT64_MAX - (unsigned)(*p - '0')) / 10,
                          2, "invalid revision");
            revision = revision * 10 + (unsigned)(*p - '0');
        }
        luaL_argcheck(L, revision != 0, 2, "revision is required");
    }
    if (op == RULE_INSERT_BEFORE) {
        before_rule_id = string(L, 2, ROUTER_ID_BYTES - 1, false);
    }
    if (op == RULE_ADD || op == RULE_INSERT_BEFORE || op == RULE_UPDATE || op == RULE_REPLACE) {
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_pushcfunction(L, claw_lua_json_encode);
        lua_pushvalue(L, 1);
        lua_call(L, 1, 1);
        size_t bytes;
        value = lua_tolstring(L, -1, &bytes);
        luaL_argcheck(L, bytes <= 128 * 1024, 1, "rule exceeds input budget");
    } else if (op == RULE_GET || op == RULE_REMOVE || op == EVENT_CANCEL || op == EVENT_RESULT) {
        value = string(L, 1, op == EVENT_CANCEL || op == EVENT_RESULT ? 47 : 63, false);
    } else if (op == EVENT_PURGE) {
        value = string(L, 1, 31, true);
        source = string(L, 2, 31, true);
    }
    claw_event_router_handle_t h = claw_lua_module_context(L, "router");
    if (!h) {
        return claw_lua_module_error(L, "unavailable", "Router is disabled");
    }
    if (op == RULE_LIST || op == RULE_GET || op == RULE_SNAPSHOT) {
        char *json = NULL;
        esp_err_t err = op == RULE_SNAPSHOT ? claw_event_router_read_rules(h, &json, &revision)
                        : op == RULE_LIST ? claw_event_router_list_rules_json(h, &json)
                        : claw_event_router_get_rule_json(h, value, &json);
        if (err != ESP_OK) {
            return error(L, err);
        }
        claw_lua_json_push_owned(L, json);
        if (op == RULE_SNAPSHOT) {
            lua_createtable(L, 0, 2);
            lua_pushvalue(L, -2);
            lua_setfield(L, -2, "rules");
            char text[24];
            snprintf(text, sizeof(text), "%" PRIu64, revision);
            lua_pushstring(L, text);
            lua_setfield(L, -2, "revision");
        }
        return 1;
    }
    if (op == ROUTER_STATS) {
        claw_event_router_stats_t stats;
        esp_err_t err = claw_event_router_get_stats(h, &stats);
        if (err != ESP_OK) {
            return error(L, err);
        }
        lua_createtable(L, 0, 8);
#define STAT(name) lua_pushinteger(L, stats.name); lua_setfield(L, -2, #name)
        STAT(queued); STAT(active); STAT(parked); STAT(admitted_count); STAT(admitted_bytes); STAT(snapshots); STAT(snapshot_bytes);
#undef STAT
        char text[24];
        snprintf(text, sizeof(text), "%" PRIu64, stats.revision);
        lua_pushstring(L, text);
        lua_setfield(L, -2, "revision");
        return 1;
    }
    if (op == ROUTER_LAST || op == EVENT_RESULT) {
        claw_event_router_result_t *r = lua_newuserdatauv(L, sizeof(*r), 0);
        esp_err_t err = op == EVENT_RESULT
                        ? claw_event_router_get_event_result(h, value, claw_lua_runtime_context(L), r)
                        : claw_event_router_get_last_result(h, r);
        if (err != ESP_OK) {
            return error(L, err);
        }
        lua_createtable(L, 0, 8);
#define NUMBER(name)                                                                                                   \
    lua_pushinteger(L, r->name);                                                                                       \
    lua_setfield(L, -2, #name)
        NUMBER(route);
        NUMBER(matched_rules);
        NUMBER(action_count);
        NUMBER(failed_actions);
        NUMBER(last_error);
#undef NUMBER
#define TEXT(name)                                                                                                     \
    lua_pushstring(L, r->name);                                                                                        \
    lua_setfield(L, -2, #name)
        TEXT(event_id);
        TEXT(first_rule_id);
        TEXT(ack);
#undef TEXT
        if (r->command_count) {
            lua_createtable(L, r->command_count, 0);
            for (unsigned i = 0; i < r->command_count; i++) {
                lua_pushstring(L, r->command_ids[i]); lua_rawseti(L, -2, i + 1);
            }
            lua_setfield(L, -2, "command_ids");
            if (r->command_count == 1) {
                lua_pushstring(L, r->command_ids[0]);
                lua_setfield(L, -2, "command_id");
            }
        }
        char timestamp[24];
        snprintf(timestamp, sizeof(timestamp), "%" PRId64, r->handled_at_ms);
        lua_pushstring(L, timestamp);
        lua_setfield(L, -2, "handled_at_ms");
        snprintf(timestamp, sizeof(timestamp), "%" PRIu64, r->revision);
        lua_pushstring(L, timestamp);
        lua_setfield(L, -2, "revision");
        return 1;
    }
    lua_createtable(L, 0, 2);
    lua_pushstring(L, op == EVENT_CANCEL || op == EVENT_PURGE ? "cancel_requested"
                   : op == RULE_REMOVE                     ? "removed"
                   : "saved");
    lua_setfield(L, -2, "status");
    if (claw_lua_runtime_stop_requested(L)) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    const claw_execution_context_t *ctx = claw_lua_runtime_context(L);
    size_t cancelled = 0;
    esp_err_t err;
    router_rule_error_t detail = {0};
    switch (op) {
    case RULE_REPLACE:
        err = claw_event_router_replace_rules_json(h, value, revision, &revision);
        break;
    case RULE_ADD:
        err = router_edit_rule_json(h, ROUTER_RULE_ADD, value, NULL, &detail);
        break;
    case RULE_INSERT_BEFORE:
        err = router_edit_rule_json(h, ROUTER_RULE_ADD, value, before_rule_id, &detail);
        break;
    case RULE_UPDATE:
        err = router_edit_rule_json(h, ROUTER_RULE_UPDATE, value, NULL, &detail);
        break;
    case RULE_REMOVE:
        err = claw_event_router_delete_rule(h, value);
        break;
    case RULE_RELOAD:
        err = claw_event_router_reload(h);
        break;
    case EVENT_CANCEL:
        err = claw_event_router_cancel_event(h, value, ctx);
        break;
    case EVENT_PURGE:
        err = claw_event_router_purge_queue(h, value, source, ctx, &cancelled);
        break;
    default:
        err = ESP_ERR_INVALID_ARG;
        break;
    }
    if (err != ESP_OK) {
        return push_error(L, err, &detail);
    }
    if (op == RULE_REPLACE) {
        char text[24];
        snprintf(text, sizeof(text), "%" PRIu64, revision);
        lua_pushstring(L, text);
        lua_setfield(L, -2, "revision");
    }
    if (op == EVENT_PURGE) {
        lua_pushinteger(L, cancelled);
        lua_setfield(L, -2, "cancelled");
    }
    return 1;
}
#define WRAP(name, op)                                                                                                 \
    static int name(lua_State *L)                                                                                      \
    {                                                                                                                  \
        return call(L, op);                                                                                            \
    }
WRAP(event_result, EVENT_RESULT)
WRAP(list, RULE_LIST)
WRAP(snapshot, RULE_SNAPSHOT) WRAP(replace, RULE_REPLACE) WRAP(stats, ROUTER_STATS)
WRAP(get, RULE_GET) WRAP(add, RULE_ADD) WRAP(update, RULE_UPDATE) WRAP(remove_rule, RULE_REMOVE)
WRAP(insert_before, RULE_INSERT_BEFORE)
WRAP(reload, RULE_RELOAD) WRAP(cancel_event, EVENT_CANCEL) WRAP(purge_queue, EVENT_PURGE)
WRAP(last_result, ROUTER_LAST)
#undef WRAP
static int open_router(lua_State *L)
{
    static const luaL_Reg functions[] = {{"list", list},
        {"snapshot", snapshot}, {"replace", replace}, {"stats", stats},
        {"get", get},
        {"add", add},
        {"insert_before", insert_before},
        {"update", update},
        {"remove", remove_rule},
        {"reload", reload},
        {"cancel", cancel_event},
        {"purge", purge_queue},
        {"last_result", last_result},
        {"result", event_result},
        {NULL, NULL}
    };
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_router_register(claw_lua_runtime_handle_t runtime, claw_event_router_handle_t router)
{
    return claw_lua_runtime_register_module(runtime, "router", open_router, router, NULL);
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_router_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_router_desc = {.id = "router", .install = install};
