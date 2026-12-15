/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Typed IM dispatch; host chat authority and native service lifetimes never come from Lua options.
#include "lua_module_im.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_im_session_command.h"
#include "claw_lua_value.h"
#include "esp_timer.h"
#include "lauxlib.h"

#define IM_CALL_TIMEOUT_MS 120000
#define IM_COMMAND_BYTES 1024
typedef enum { IM_MESSAGE, IM_IMAGE, IM_FILE } send_kind_t;
typedef enum { IM_SESSION_GET, IM_SESSION_SELECT, IM_SESSION_COMMAND } session_kind_t;

typedef struct {
    claw_im_gateway_handle_t gateway;
    claw_im_session_handle_t sessions;
} im_module_t;
typedef struct {
    const char *channel, *chat_id;
} im_target_t;

static int im_error(lua_State *L, esp_err_t err)
{
    claw_lua_runtime_check_interrupt(L);
    const char *code = err == ESP_ERR_NOT_ALLOWED     ? "forbidden"
                       : err == ESP_ERR_NOT_FOUND     ? "not_found"
                       : err == ESP_ERR_INVALID_STATE ? "invalid_state"
                       : err == ESP_ERR_INVALID_SIZE  ? "too_large"
                       : err == ESP_ERR_INVALID_ARG   ? "invalid_argument"
                       : err == ESP_ERR_NO_MEM        ? "no_memory"
                       : err == ESP_ERR_NOT_SUPPORTED ? "unsupported"
                       : err == ESP_ERR_TIMEOUT       ? "timeout"
                       : err == CLAW_IM_ERR_CANCELLED ? "cancelled"
                       : "im_failed";
    return claw_lua_module_error(L, code, esp_err_to_name(err));
}

static bool restricted(const claw_execution_context_t *ctx)
{
    return ctx->source == CLAW_EXECUTION_MODEL || ctx->source == CLAW_EXECUTION_MCP;
}

static bool validate_utf8(void *ctx, const char *bytes, size_t size)
{
    (void)ctx;
    (void)bytes;
    (void)size;
    return true;
}

static const char *field(lua_State *L, const char *key, size_t maximum, bool required)
{
    lua_getfield(L, 1, key);
    if (!required && lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return NULL;
    }
    luaL_checktype(L, -1, LUA_TSTRING);
    size_t size;
    const char *text = lua_tolstring(L, -1, &size);
    luaL_argcheck(L, size <= maximum && (!required || size) && strlen(text) == size, 1,
                  "field is empty, too long, or contains NUL");
    luaL_argcheck(L, claw_lua_json_write(L, -1, validate_utf8, NULL) == CLAW_LUA_VALUE_OK, 1,
                  "field is not valid UTF-8");
    // Keep the string rooted even when a table's __index created it.
    return text;
}

static void keys(lua_State *L, const char *const *allowed)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushnil(L);
    while (lua_next(L, 1)) {
        bool found = false;
        if (lua_type(L, -2) == LUA_TSTRING) {
            size_t length;
            const char *name = lua_tolstring(L, -2, &length);
            for (size_t i = 0; allowed[i]; ++i) {
                if (strlen(allowed[i]) == length && !memcmp(name, allowed[i], length)) {
                    found = true;
                }
            }
        }
        luaL_argcheck(L, found, 1, "unknown IM option");
        lua_pop(L, 1);
    }
}

static esp_err_t target(lua_State *L, const claw_execution_context_t *ctx, im_target_t *out)
{
    out->channel = field(L, "channel", CLAW_IM_CHANNEL_BYTES - 1, false);
    out->chat_id = field(L, "chat_id", CLAW_IM_CHAT_BYTES - 1, false);
    if (!out->channel) {
        out->channel = ctx->channel;
    }
    if (!out->chat_id) {
        out->chat_id = ctx->chat_id;
    }
    if (restricted(ctx) && (!ctx->channel || !ctx->chat_id || !ctx->channel[0] || !ctx->chat_id[0] || !out->channel ||
                            !out->chat_id || strcmp(ctx->channel, out->channel) || strcmp(ctx->chat_id, out->chat_id))) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (!out->channel || !out->channel[0] || strlen(out->channel) >= CLAW_IM_CHANNEL_BYTES || !out->chat_id ||
            !out->chat_id[0] || strlen(out->chat_id) >= CLAW_IM_CHAT_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static bool stopped(void *ctx)
{
    return claw_lua_runtime_stop_requested(ctx);
}

static void receipt(lua_State *L, const im_target_t *to, const char *status)
{
    lua_createtable(L, 0, 4);
    lua_pushstring(L, to->channel);
    lua_setfield(L, -2, "channel");
    lua_pushstring(L, to->chat_id);
    lua_setfield(L, -2, "chat_id");
    lua_pushstring(L, status);
    lua_setfield(L, -2, "status");
}

static int send(lua_State *L, send_kind_t kind)
{
    static const char *const message_keys[] = {"channel",    "chat_id",  "message",    "message_id",
                                               "event_type", "link_url", "link_label", NULL
                                              };
    static const char *const media_keys[] = {"channel", "chat_id", "path", "caption", NULL};
    keys(L, kind == IM_MESSAGE ? message_keys : media_keys);
    im_module_t *module = claw_lua_module_context(L, "im");
    const claw_execution_context_t *ctx = claw_lua_runtime_context(L);
    if (!module || !ctx) {
        return claw_lua_module_error(L, "unavailable", "IM host context is unavailable");
    }
    im_target_t to;
    esp_err_t err = target(L, ctx, &to);
    if (err != ESP_OK) {
        return im_error(L, err);
    }
    claw_im_gateway_control_t control = {.stop_requested = stopped, .ctx = L};
    if (kind == IM_MESSAGE) {
        claw_im_gateway_message_t message = {.channel = to.channel, .chat_id = to.chat_id, .session_id = ctx->session_id, .control = &control};
        message.message = field(L, "message", CLAW_IM_TEXT_BYTES, true);
        message.message_id = field(L, "message_id", CLAW_IM_CHAT_BYTES - 1, false);
        message.event_type = field(L, "event_type", CLAW_IM_EVENT_BYTES - 1, false);
        message.link_url = field(L, "link_url", CLAW_IM_LINK_URL_BYTES - 1, false);
        message.link_label = field(L, "link_label", CLAW_IM_LINK_LABEL_BYTES - 1, false);
        receipt(L, &to, "accepted");
        uint32_t remaining = claw_lua_runtime_remaining_ms(L, IM_CALL_TIMEOUT_MS);
        if (!remaining) {
            return im_error(L, CLAW_IM_ERR_CANCELLED);
        }
        control.deadline_us = esp_timer_get_time() + (int64_t)remaining * 1000;
        err = claw_im_gateway_send_message(module->gateway, &message);
    } else {
        claw_im_gateway_media_t media = {.channel = to.channel, .chat_id = to.chat_id, .control = &control};
        media.path = field(L, "path", CLAW_IM_PATH_BYTES - 1, true);
        media.caption = field(L, "caption", CLAW_IM_TEXT_BYTES, false);
        if (!claw_lua_runtime_path_access(L, media.path, false, false)) {
            return im_error(L, ESP_ERR_NOT_ALLOWED);
        }
        receipt(L, &to, "accepted");
        uint32_t remaining = claw_lua_runtime_remaining_ms(L, IM_CALL_TIMEOUT_MS);
        if (!remaining) {
            return im_error(L, CLAW_IM_ERR_CANCELLED);
        }
        control.deadline_us = esp_timer_get_time() + (int64_t)remaining * 1000;
        err = kind == IM_IMAGE ? claw_im_gateway_send_image(module->gateway, &media)
              : claw_im_gateway_send_file(module->gateway, &media);
    }
    claw_lua_runtime_check_interrupt(L);
    return err == ESP_OK ? 1 : im_error(L, err);
}

static int send_message(lua_State *L)
{
    return send(L, IM_MESSAGE);
}

static int send_image(lua_State *L)
{
    return send(L, IM_IMAGE);
}

static int send_file(lua_State *L)
{
    return send(L, IM_FILE);
}

static void push_id(lua_State *L, uint32_t id)
{
    if ((uint64_t)id <= (uint64_t)LUA_MAXINTEGER) {
        lua_pushinteger(L, (lua_Integer)id);
    } else {
        char text[16];
        snprintf(text, sizeof(text), "%" PRIu32, id);
        lua_pushstring(L, text);
    }
}

static uint32_t read_id(lua_State *L)
{
    lua_getfield(L, 1, "session_id");
    if (lua_isinteger(L, -1)) {
        lua_Integer id = lua_tointeger(L, -1);
        luaL_argcheck(L, id > 0 && (uint64_t)id <= UINT32_MAX, 1, "session_id out of range");
        return (uint32_t)id;
    }
    luaL_checktype(L, -1, LUA_TSTRING);
    size_t length;
    const char *text = lua_tolstring(L, -1, &length);
    luaL_argcheck(L, length > 0 && length <= 10, 1, "session_id must be a decimal integer or string");
    uint64_t id = 0;
    for (size_t i = 0; i < length; ++i) {
        luaL_argcheck(L, text[i] >= '0' && text[i] <= '9', 1, "session_id must contain digits only");
        id = id * 10 + (unsigned)(text[i] - '0');
    }
    luaL_argcheck(L, id > 0 && id <= UINT32_MAX, 1, "session_id out of range");
    return (uint32_t)id;
}

static int session(lua_State *L, session_kind_t kind)
{
    static const char *const get_keys[] = {"channel", "chat_id", NULL};
    static const char *const select_keys[] = {"channel", "chat_id", "session_id", NULL};
    static const char *const command_keys[] = {"channel", "chat_id", "message", NULL};
    if (kind == IM_SESSION_GET && lua_gettop(L) == 0) {
        lua_newtable(L);
    }
    keys(L, kind == IM_SESSION_SELECT ? select_keys : kind == IM_SESSION_COMMAND ? command_keys : get_keys);
    im_module_t *module = claw_lua_module_context(L, "im");
    const claw_execution_context_t *ctx = claw_lua_runtime_context(L);
    if (!module || !ctx) {
        return claw_lua_module_error(L, "unavailable", "IM host context is unavailable");
    }
    if (kind != IM_SESSION_GET && restricted(ctx)) {
        return im_error(L, ESP_ERR_NOT_ALLOWED);
    }
    im_target_t to;
    esp_err_t err = target(L, ctx, &to);
    if (err != ESP_OK) {
        return im_error(L, err);
    }
    if (kind == IM_SESSION_COMMAND) {
        const char *message = field(L, "message", IM_COMMAND_BYTES, true);
        claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
        err = claw_lua_buffer_resize(buffer, CLAW_IM_SESSION_COMMAND_BYTES);
        if (err != ESP_OK) {
            return im_error(L, err);
        }
        claw_execution_context_t command_ctx = *ctx;
        command_ctx.channel = to.channel;
        command_ctx.chat_id = to.chat_id;
        if (claw_lua_runtime_stop_requested(L)) {
            claw_lua_buffer_release(buffer);
            return im_error(L, CLAW_IM_ERR_CANCELLED);
        }
        err = claw_im_session_command(module->sessions, &command_ctx, message, claw_lua_buffer_data(buffer),
                                      claw_lua_buffer_capacity(buffer));
        if (err != ESP_OK) {
            claw_lua_buffer_release(buffer);
            return im_error(L, err);
        }
        lua_pushstring(L, claw_lua_buffer_data(buffer));
        claw_lua_buffer_release(buffer);
        claw_lua_runtime_check_interrupt(L);
        return 1;
    }
    uint32_t id = 0;
    if (kind == IM_SESSION_SELECT) {
        id = read_id(L);
        receipt(L, &to, "selected");
        push_id(L, id);
        lua_setfield(L, -2, "session_id");
        if (claw_lua_runtime_stop_requested(L)) {
            return im_error(L, CLAW_IM_ERR_CANCELLED);
        }
        err = claw_im_session_select(module->sessions, to.channel, to.chat_id, id);
    } else {
        err = claw_im_session_get_selected(module->sessions, to.channel, to.chat_id, &id);
        if (err == ESP_OK) {
            receipt(L, &to, "selected");
            push_id(L, id);
            lua_setfield(L, -2, "session_id");
        }
    }
    claw_lua_runtime_check_interrupt(L);
    return err == ESP_OK ? 1 : im_error(L, err);
}

static int session_get(lua_State *L)
{
    return session(L, IM_SESSION_GET);
}

static int session_select(lua_State *L)
{
    return session(L, IM_SESSION_SELECT);
}

static int session_command(lua_State *L)
{
    return session(L, IM_SESSION_COMMAND);
}

static int open_im(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"send_message", send_message}, {"send_image", send_image}, {"send_file", send_file}, {NULL, NULL}
    };
    static const luaL_Reg sessions[] = {
        {"get", session_get}, {"select", session_select}, {"command", session_command}, {NULL, NULL}
    };
    luaL_newlib(L, functions);
    luaL_newlib(L, sessions);
    lua_setfield(L, -2, "session");
    return 1;
}

esp_err_t lua_module_im_register(claw_lua_runtime_handle_t runtime, claw_im_gateway_handle_t gateway,
                                 claw_im_session_handle_t sessions)
{
    if (!runtime || !gateway || !sessions) {
        return ESP_ERR_INVALID_ARG;
    }
    im_module_t *module = calloc(1, sizeof(*module));
    if (!module) {
        return ESP_ERR_NO_MEM;
    }
    module->gateway = gateway;
    module->sessions = sessions;
    esp_err_t err = claw_lua_runtime_register_module(runtime, "im", open_im, module, free);
    if (err != ESP_OK) {
        free(module);
    }
    return err;
}
