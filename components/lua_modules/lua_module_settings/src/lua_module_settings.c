/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_settings.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_wait.h"
#include "esp_timer.h"
#include "lauxlib.h"

#define SETTINGS_MODULE_NAME  "settings"
#define SETTINGS_TIMEOUT_MS   10000
#define SETTINGS_POLL_MS      50
#define SETTINGS_VALUE_BUF_SZ 320

static const lua_module_settings_config_t *settings_cfg(lua_State *L)
{
    const lua_module_settings_config_t *cfg = claw_lua_module_context(L, SETTINGS_MODULE_NAME);
    if (!cfg || !cfg->find_public || !cfg->read_public || !cfg->foreach_public ||
            !cfg->foreach_schema || !cfg->submit || !cfg->poll || !cfg->ctx) {
        luaL_error(L, "settings module is not configured");
    }
    return cfg;
}

static void push_typed_value(lua_State *L, const settings_field_t *desc, const char *text)
{
    if (desc->type == SETTINGS_BOOL) {
        lua_pushboolean(L, strcmp(text, "true") == 0);
        return;
    }
    if (desc->type == SETTINGS_UINT) {
        errno = 0;
        char *end = NULL;
        unsigned long value = strtoul(text, &end, 10);
        if (errno == 0 && end != text && *end == '\0') {
            lua_pushinteger(L, (lua_Integer)value);
            return;
        }
    }
    lua_pushstring(L, text);
}

static void foreach_push_cb(const settings_field_t *field, const char *value, void *arg)
{
    lua_State *L = arg;
    push_typed_value(L, field, value);
    lua_setfield(L, -2, field->name);
}

static int settings_err(lua_State *L, esp_err_t err)
{
    switch (err) {
    case ESP_ERR_NOT_FOUND:
        return claw_lua_module_error(L, "not_found", "setting not found or not accessible");
    case ESP_ERR_INVALID_STATE:
        return claw_lua_module_error(L, "busy", "settings are busy; retry later");
    case ESP_ERR_INVALID_ARG:
        return claw_lua_module_error(L, "invalid_arg", "invalid setting value");
    case ESP_ERR_NOT_SUPPORTED:
        return claw_lua_module_error(L, "unsupported", "setting unavailable on this device");
    case ESP_ERR_TIMEOUT:
        return claw_lua_module_error(L, "timeout", "settings operation timed out");
    default:
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
}

static void push_field_schema(lua_State *L, const settings_field_t *desc)
{
    lua_newtable(L);
    const char *type_name = desc->type == SETTINGS_BOOL ? "boolean" :
                            desc->type == SETTINGS_UINT ? "integer" : "string";
    lua_pushstring(L, type_name);
    lua_setfield(L, -2, "type");

    push_typed_value(L, desc, desc->fallback ? desc->fallback : "");
    lua_setfield(L, -2, "default");

    if (desc->type == SETTINGS_UINT) {
        lua_pushinteger(L, (lua_Integer)desc->minimum);
        lua_setfield(L, -2, "min");
        lua_pushinteger(L, (lua_Integer)desc->maximum);
        lua_setfield(L, -2, "max");
    } else if (desc->type == SETTINGS_TEXT) {
        lua_pushinteger(L, (lua_Integer)(desc->size > 0 ? desc->size - 1 : 0));
        lua_setfield(L, -2, "max_len");
        if (desc->choices && desc->choices[0]) {
            lua_newtable(L);
            lua_Integer idx = 1;
            const char *p = desc->choices;
            while (*p) {
                const char *sep = strchr(p, '|');
                size_t len = sep ? (size_t)(sep - p) : strlen(p);
                if (len > 0) {
                    lua_pushlstring(L, p, len);
                    lua_rawseti(L, -2, idx++);
                }
                if (!sep) {
                    break;
                }
                p = sep + 1;
            }
            lua_setfield(L, -2, "options");
        }
    }
}

static void foreach_schema_push_cb(const settings_field_t *field, void *arg)
{
    lua_State *L = arg;
    push_field_schema(L, field);
    lua_setfield(L, -2, field->name);
}

static int lua_settings_schema(lua_State *L)
{
    const lua_module_settings_config_t *cfg = settings_cfg(L);
    if (lua_isnoneornil(L, 1)) {
        lua_newtable(L);
        cfg->foreach_schema(cfg->ctx, foreach_schema_push_cb, L);
        return 1;
    }
    const char *name = luaL_checkstring(L, 1);
    const settings_field_t *desc = cfg->find_public(cfg->ctx, name);
    if (!desc) {
        return settings_err(L, ESP_ERR_NOT_FOUND);
    }
    push_field_schema(L, desc);
    return 1;
}

static bool text_in_choices(const char *choices, const char *value, size_t len)
{
    if (!choices || !choices[0] || len == 0) {
        return true;
    }
    const char *p = choices;
    while (*p) {
        const char *sep = strchr(p, '|');
        size_t tok_len = sep ? (size_t)(sep - p) : strlen(p);
        if (tok_len == len && memcmp(p, value, len) == 0) {
            return true;
        }
        if (!sep) {
            break;
        }
        p = sep + 1;
    }
    return false;
}

static int lua_settings_get(lua_State *L)
{
    const lua_module_settings_config_t *cfg = settings_cfg(L);
    if (lua_isnoneornil(L, 1)) {
        lua_newtable(L);
        esp_err_t err = cfg->foreach_public(cfg->ctx, foreach_push_cb, L);
        if (err != ESP_OK) {
            lua_pop(L, 1);
            return settings_err(L, err);
        }
        return 1;
    }
    const char *name = luaL_checkstring(L, 1);
    const settings_field_t *desc = cfg->find_public(cfg->ctx, name);
    if (!desc) {
        return settings_err(L, ESP_ERR_NOT_FOUND);
    }
    char stack_buf[SETTINGS_VALUE_BUF_SZ];
    char *buf = stack_buf;
    size_t cap = sizeof(stack_buf);
    bool heap_buf = false;
    if (desc->size > sizeof(stack_buf)) {
        buf = malloc(desc->size);
        if (!buf) {
            return settings_err(L, ESP_ERR_NO_MEM);
        }
        cap = desc->size;
        heap_buf = true;
    }
    esp_err_t err = cfg->read_public(cfg->ctx, name, buf, cap);
    if (err != ESP_OK) {
        if (heap_buf) {
            free(buf);
            buf = NULL;
        }
        return settings_err(L, err);
    }
    push_typed_value(L, desc, buf);
    if (heap_buf) {
        free(buf);
        buf = NULL;
    }
    return 1;
}

static bool encode_value_to_patch(lua_State *L, cJSON *patch, const settings_field_t *desc, int value_idx, const char **err_msg)
{
    char encoded[32];
    const char *str = NULL;
    if (desc->type == SETTINGS_BOOL) {
        if (lua_type(L, value_idx) != LUA_TBOOLEAN) {
            *err_msg = "expected boolean value";
            return false;
        }
        str = lua_toboolean(L, value_idx) ? "true" : "false";
    } else if (desc->type == SETTINGS_UINT) {
        if (lua_type(L, value_idx) != LUA_TNUMBER) {
            *err_msg = "expected integer value";
            return false;
        }
        int valid = 0;
        lua_Integer v = lua_tointegerx(L, value_idx, &valid);
        if (!valid || v < 0 || (uint64_t)v < (uint64_t)desc->minimum || (uint64_t)v > (uint64_t)desc->maximum) {
            *err_msg = "integer value out of range";
            return false;
        }
        snprintf(encoded, sizeof(encoded), "%lu", (unsigned long)v);
        str = encoded;
    } else {
        if (lua_type(L, value_idx) != LUA_TSTRING) {
            *err_msg = "expected string value";
            return false;
        }
        size_t len = 0;
        str = lua_tolstring(L, value_idx, &len);
        if (len >= desc->size || strlen(str) != len) {
            *err_msg = "string value too long or contains NUL";
            return false;
        }
        if (!text_in_choices(desc->choices, str, len)) {
            *err_msg = "value not in allowed options";
            return false;
        }
    }
    if (!cJSON_AddStringToObject(patch, desc->name, str)) {
        *err_msg = "out of memory";
        return false;
    }
    return true;
}

static int lua_settings_set(lua_State *L)
{
    const lua_module_settings_config_t *cfg = settings_cfg(L);
    // Run throwing Lua checks and interrupt checks before allocating patch to avoid leaks on longjmp.
    claw_lua_runtime_check_interrupt(L);
    bool is_table = lua_istable(L, 1);
    const settings_field_t *single_desc = NULL;
    if (!is_table) {
        const char *name = luaL_checkstring(L, 1);
        luaL_checkany(L, 2);
        single_desc = cfg->find_public(cfg->ctx, name);
        if (!single_desc) {
            return settings_err(L, ESP_ERR_NOT_FOUND);
        }
    }

    cJSON *patch = cJSON_CreateObject();
    if (!patch) {
        return settings_err(L, ESP_ERR_NO_MEM);
    }

    const char *err_msg = NULL;
    bool ok = true;
    if (is_table) {
        lua_pushnil(L);
        while (lua_next(L, 1) != 0) {
            if (lua_type(L, -2) != LUA_TSTRING) {
                lua_pop(L, 2);
                err_msg = "setting keys must be strings";
                ok = false;
                break;
            }
            size_t key_len = 0;
            const char *name = lua_tolstring(L, -2, &key_len);
            if (!name || strlen(name) != key_len) {
                lua_pop(L, 2);
                err_msg = "setting keys must not contain NUL";
                ok = false;
                break;
            }
            const settings_field_t *desc = cfg->find_public(cfg->ctx, name);
            if (!desc) {
                lua_pop(L, 2);
                cJSON_Delete(patch);
                patch = NULL;
                return settings_err(L, ESP_ERR_NOT_FOUND);
            }
            ok = encode_value_to_patch(L, patch, desc, lua_gettop(L), &err_msg);
            lua_pop(L, 1);
            if (!ok) {
                lua_pop(L, 1);
                break;
            }
        }
        if (ok && !patch->child) {
            cJSON_Delete(patch);
            patch = NULL;
            lua_pushboolean(L, true);
            return 1;
        }
    } else {
        ok = encode_value_to_patch(L, patch, single_desc, 2, &err_msg);
    }

    if (!ok) {
        cJSON_Delete(patch);
        patch = NULL;
        return luaL_error(L, "settings.set: %s", err_msg ? err_msg : "invalid argument");
    }

    uint32_t operation = 0;
    esp_err_t err = cfg->submit(cfg->ctx, patch, &operation);
    if (err != ESP_OK) {
        cJSON_Delete(patch);
        patch = NULL;
        return settings_err(L, err);
    }
    patch = NULL;

    int64_t deadline_us = esp_timer_get_time() + (int64_t)SETTINGS_TIMEOUT_MS * 1000;
    for (;;) {
        claw_lua_runtime_check_interrupt(L);
        bool done = false;
        esp_err_t result = ESP_OK;
        err = cfg->poll(cfg->ctx, operation, &done, &result);
        if (err == ESP_ERR_NOT_FOUND) {
            return claw_lua_module_error(L, "busy", "a later settings change replaced this operation");
        }
        if (err != ESP_OK) {
            return settings_err(L, err);
        }
        if (done) {
            if (result != ESP_OK) {
                return settings_err(L, result);
            }
            lua_pushboolean(L, true);
            return 1;
        }
        if (esp_timer_get_time() >= deadline_us) {
            return settings_err(L, ESP_ERR_TIMEOUT);
        }
        claw_lua_sleep_ms(L, SETTINGS_POLL_MS);
    }
}

int luaopen_settings(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"get", lua_settings_get},
        {"set", lua_settings_set},
        {"schema", lua_settings_schema},
        {NULL, NULL},
    };
    luaL_newlib(L, funcs);
    return 1;
}

esp_err_t lua_module_settings_register(claw_lua_runtime_handle_t runtime, const lua_module_settings_config_t *config)
{
    if (!runtime || !config || !config->find_public || !config->read_public ||
            !config->foreach_public || !config->foreach_schema || !config->submit || !config->poll || !config->ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    lua_module_settings_config_t *copy = malloc(sizeof(*copy));
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    *copy = *config;
    esp_err_t err = claw_lua_runtime_register_module(runtime, SETTINGS_MODULE_NAME, luaopen_settings, copy, free);
    if (err != ESP_OK) {
        free(copy);
        copy = NULL;
    }
    return err;
}

static esp_err_t lua_module_settings_install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_settings_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_settings_desc = {
    .id = SETTINGS_MODULE_NAME,
    .install = lua_module_settings_install,
};
