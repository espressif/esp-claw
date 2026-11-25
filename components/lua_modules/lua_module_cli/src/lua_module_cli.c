/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Instance-owned CLI callbacks write directly to a budgeted stream, including on picolibc.
#include "lua_module_cli.h"
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"
#include "claw_lua_value.h"

#define CLI_MAX_COMMANDS 64
#define CLI_MAX_COMMAND_BYTES 1024
#define CLI_MAX_ARGUMENTS 16
#define CLI_MAX_OUTPUT_BYTES (64 * 1024)
#define CLI_MAX_NAME_BYTES 64
#define CLI_MAX_DESCRIPTION_BYTES 512
#define CLI_CALL_METATABLE "claw.cli.call"

struct lua_cli_t {
    lua_cli_config_t config;
    lua_cli_command_t *commands;
    size_t count;
    SemaphoreHandle_t mutex;
};
struct lua_cli_call_t {
    lua_State *L;
    lua_cli_handle_t module;
    claw_lua_buffer_handle_t output;
    FILE *stream;
    size_t size;
    bool locked, overflow, stopped;
    char line[CLI_MAX_COMMAND_BYTES + 1];
    const char *argv[CLI_MAX_ARGUMENTS + 1];
};

FILE *lua_cli_call_output(lua_cli_call_handle_t call)
{
    return call->stream;
}

bool lua_cli_call_stop_requested(lua_cli_call_handle_t call)
{
    call->stopped =
        call->stopped || claw_lua_runtime_stop_requested(call->L) || !claw_lua_runtime_remaining_ms(call->L, 1);
    return call->stopped || call->overflow;
}

const claw_execution_context_t *lua_cli_call_context(lua_cli_call_handle_t call)
{
    return claw_lua_runtime_context(call->L);
}

static ssize_t cli_write(void *ctx, const char *bytes, size_t size)
{
    lua_cli_call_handle_t call = ctx;
    if (lua_cli_call_stop_requested(call)) {
        errno = ECANCELED;
        return -1;
    }
    size_t available = call->module->config.max_output_bytes - call->size;
    size_t copied = size > available ? available : size;
    if (copied) {
        memcpy((char *)claw_lua_buffer_data(call->output) + call->size, bytes, copied);
    }
    call->size += copied;
    if (copied != size) {
        call->overflow = true;
        errno = EFBIG;
        return -1;
    }
    return (ssize_t)size;
}

static void cli_call_dispose(lua_cli_call_handle_t call)
{
    if (call->stream) {
        fclose(call->stream);
        call->stream = NULL;
    }
    if (call->locked) {
        xSemaphoreGive(call->module->mutex);
        call->locked = false;
    }
}

static int cli_call_gc(lua_State *L)
{
    cli_call_dispose(lua_touserdata(L, 1));
    return 0;
}

static bool cli_validate_bytes(void *ctx, const char *text, size_t size)
{
    (void)ctx;
    (void)text;
    (void)size;
    return true;
}

static void cli_push_output(lua_State *L, lua_cli_call_handle_t call)
{
    int table = lua_gettop(L);
    const unsigned char *bytes = claw_lua_buffer_data(call->output);
    lua_pushlstring(L, (const char *)bytes, call->size);
    bool binary = claw_lua_json_write(L, -1, cli_validate_bytes, NULL) == CLAW_LUA_VALUE_UTF8;
    if (binary) {
        lua_pop(L, 1);
        static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        size_t size = (call->size + 2) / 3 * 4, cursor = 0;
        char *encoded = lua_newuserdatauv(L, size, 0);
        for (size_t i = 0; i < call->size; i += 3) {
            unsigned value = (unsigned)bytes[i] << 16;
            if (i + 1 < call->size) {
                value |= (unsigned)bytes[i + 1] << 8;
            }
            if (i + 2 < call->size) {
                value |= bytes[i + 2];
            }
            encoded[cursor++] = alphabet[value >> 18];
            encoded[cursor++] = alphabet[(value >> 12) & 63];
            encoded[cursor++] = i + 1 < call->size ? alphabet[(value >> 6) & 63] : '=';
            encoded[cursor++] = i + 2 < call->size ? alphabet[value & 63] : '=';
        }
        lua_pushlstring(L, encoded, size);
        lua_remove(L, -2);
    }
    lua_setfield(L, table, "stdout");
    lua_pushstring(L, binary ? "base64" : "utf-8");
    lua_setfield(L, table, "stdout_encoding");
}

// Parse only argv quoting/escaping. There are no shell expansions or operators.
static int cli_split(lua_cli_call_handle_t call)
{
    char *read = call->line, *write = call->line;
    int count = 0;
    while (*read) {
        while (isspace((unsigned char) * read)) {
            ++read;
        }
        if (!*read) {
            break;
        }
        if (count == CLI_MAX_ARGUMENTS) {
            return -1;
        }
        call->argv[count++] = write;
        char quote = 0;
        while (*read && (quote || !isspace((unsigned char) * read))) {
            char byte = *read++;
            if (byte == '\\') {
                if (!*read) {
                    return -1;
                }
                *write++ = *read++;
            } else if (quote && byte == quote) {
                quote = 0;
            } else if (!quote && (byte == '\'' || byte == '"')) {
                quote = byte;
            } else {
                *write++ = byte;
            }
        }
        if (quote) {
            return -1;
        }
        // Advance before writing the terminator: read/write can point to the same space.
        while (isspace((unsigned char) * read)) {
            ++read;
        }
        *write++ = 0;
    }
    call->argv[count] = NULL;
    return count && call->argv[0][0] ? count : -1;
}

static int cli_run(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TSTRING);
    size_t length;
    const char *line = lua_tolstring(L, 1, &length);
    luaL_argcheck(L, length > 0 && length <= CLI_MAX_COMMAND_BYTES && strlen(line) == length, 1,
                  "command exceeds 1024 bytes or contains NUL");
    lua_cli_handle_t module = claw_lua_module_context(L, "cli");
    lua_cli_call_handle_t call = lua_newuserdatauv(L, sizeof(*call), 0);
    memset(call, 0, sizeof(*call));
    call->L = L;
    call->module = module;
    memcpy(call->line, line, length + 1);
    if (luaL_newmetatable(L, CLI_CALL_METATABLE)) {
        lua_pushcfunction(L, cli_call_gc);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, cli_call_gc);
        lua_setfield(L, -2, "__close");
    }
    lua_setmetatable(L, -2);
    lua_toclose(L, lua_gettop(L));
    int argc = cli_split(call);
    if (argc < 0) {
        return claw_lua_module_error(L, "invalid_command", "Invalid quoting or more than 16 arguments");
    }
    call->output = claw_lua_buffer_new(L);
    if (claw_lua_buffer_resize(call->output, module->config.max_output_bytes) != ESP_OK) {
        return claw_lua_module_error(L, "no_memory", "CLI output exceeds the shared allocation budget");
    }
    if (xSemaphoreTake(module->mutex, 0) != pdTRUE) {
        return claw_lua_module_error(L, "busy", "Another command is executing; recursive CLI calls are not permitted");
    }
    call->locked = true;
    const lua_cli_command_t *command = NULL;
    for (size_t i = 0; i < module->count; ++i) {
        if (!strcmp(call->argv[0], module->commands[i].name)) {
            command = &module->commands[i];
            break;
        }
    }
    if (!command) {
        cli_call_dispose(call);
        return claw_lua_module_error(L, "command_denied", "Command is not registered in this CLI allowlist");
    }
    if (lua_cli_call_stop_requested(call)) {
        cli_call_dispose(call);
        return claw_lua_module_error(L, "cancelled", "Job stopped before CLI dispatch");
    }
    const cookie_io_functions_t io = {.write = cli_write};
    call->stream = fopencookie(call, "w", io);
    if (!call->stream || setvbuf(call->stream, NULL, _IONBF, 0)) {
        cli_call_dispose(call);
        return claw_lua_module_error(L, "no_memory", "Cannot create CLI output stream");
    }
    int exit_code = command->execute(call, argc, call->argv, command->user_ctx);
    bool io_error = fflush(call->stream) != 0 || ferror(call->stream);
    (void)lua_cli_call_stop_requested(call);
    cli_call_dispose(call);
    if (call->stopped) {
        return claw_lua_module_error(L, "cancelled", "CLI command observed job cancellation or deadline");
    }
    if (call->overflow || io_error || exit_code) {
        int count = claw_lua_module_error(L,
                                          call->overflow ? "output_too_large"
                                          : io_error     ? "output_failed"
                                          : "command_failed",
                                          call->overflow ? "CLI output exceeded its configured byte limit"
                                          : "CLI command failed");
        lua_pushinteger(L, exit_code);
        lua_setfield(L, -2, "exit_code");
        lua_pushboolean(L, call->overflow);
        lua_setfield(L, -2, "truncated");
        cli_push_output(L, call);
        return count;
    }
    lua_createtable(L, 0, 2);
    lua_pushinteger(L, exit_code);
    lua_setfield(L, -2, "exit_code");
    cli_push_output(L, call);
    return 1;
}

static int cli_commands(lua_State *L)
{
    lua_cli_handle_t module = claw_lua_module_context(L, "cli");
    // Reuse the owning guard so a Lua allocation failure releases the lock.
    lua_cli_call_handle_t guard = lua_newuserdatauv(L, sizeof(*guard), 0);
    memset(guard, 0, sizeof(*guard));
    guard->module = module;
    if (luaL_newmetatable(L, CLI_CALL_METATABLE)) {
        lua_pushcfunction(L, cli_call_gc);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, cli_call_gc);
        lua_setfield(L, -2, "__close");
    }
    lua_setmetatable(L, -2);
    lua_toclose(L, lua_gettop(L));
    if (xSemaphoreTake(module->mutex, 0) != pdTRUE) {
        return claw_lua_module_error(L, "busy", "CLI allowlist is in use");
    }
    guard->locked = true;
    claw_lua_json_new_array(L);
    for (size_t i = 0; i < module->count; ++i) {
        const lua_cli_command_t *command = &module->commands[i];
        lua_createtable(L, 0, 3);
        lua_pushstring(L, command->name);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, command->description);
        lua_setfield(L, -2, "description");
        lua_pushstring(L, command->usage);
        lua_setfield(L, -2, "usage");
        lua_rawseti(L, -2, i + 1);
    }
    cli_call_dispose(guard);
    return 1;
}

static int cli_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"run", cli_run}, {"commands", cli_commands}, {NULL, NULL}};
    luaL_newlib(L, functions);
    return 1;
}

static void cli_command_free(lua_cli_command_t *command)
{
    free((void *)command->name);
    free((void *)command->description);
    free((void *)command->usage);
    memset(command, 0, sizeof(*command));
}

static void cli_delete(void *ctx)
{
    lua_cli_handle_t module = ctx;
    for (size_t i = 0; i < module->count; ++i) {
        cli_command_free(&module->commands[i]);
    }
    if (module->mutex) {
        vSemaphoreDelete(module->mutex);
    }
    free(module->commands);
    free(module);
}

esp_err_t lua_cli_register_command(lua_cli_handle_t module, const lua_cli_command_t *command)
{
    if (!module || !command || !command->name || !command->name[0] || strlen(command->name) >= CLI_MAX_NAME_BYTES ||
            !command->execute || !command->description || strlen(command->description) >= CLI_MAX_DESCRIPTION_BYTES ||
            !command->usage || strlen(command->usage) >= CLI_MAX_DESCRIPTION_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    for (const unsigned char *p = (const unsigned char *)command->name; *p; ++p) {
        if (!isalnum(*p) && *p != '_' && *p != '-' && *p != '.') {
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (xSemaphoreTake(module->mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = module->count >= module->config.max_commands ? ESP_ERR_INVALID_SIZE : ESP_OK;
    for (size_t i = 0; i < module->count; ++i) {
        if (!strcmp(command->name, module->commands[i].name)) {
            err = ESP_ERR_INVALID_STATE;
        }
    }
    if (err == ESP_OK) {
        lua_cli_command_t *copy = &module->commands[module->count];
        *copy = *command;
        copy->name = strdup(command->name);
        copy->description = strdup(command->description);
        copy->usage = strdup(command->usage);
        if (!copy->name || !copy->description || !copy->usage) {
            cli_command_free(copy);
            err = ESP_ERR_NO_MEM;
        } else {
            ++module->count;
        }
    }
    xSemaphoreGive(module->mutex);
    return err;
}

esp_err_t lua_module_cli_register(claw_lua_runtime_handle_t runtime, const lua_cli_config_t *config,
                                  lua_cli_handle_t *out)
{
    if (!runtime || !config || !out || !config->max_commands || config->max_commands > CLI_MAX_COMMANDS ||
            !config->max_output_bytes || config->max_output_bytes > CLI_MAX_OUTPUT_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    lua_cli_handle_t module = calloc(1, sizeof(*module));
    if (!module) {
        return ESP_ERR_NO_MEM;
    }
    module->config = *config;
    module->commands = calloc(config->max_commands, sizeof(*module->commands));
    module->mutex = xSemaphoreCreateMutex();
    if (!module->commands || !module->mutex) {
        cli_delete(module);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_lua_runtime_register_module(runtime, "cli", cli_open, module, cli_delete);
    if (err != ESP_OK) {
        cli_delete(module);
    } else {
        *out = module;
    }
    return err;
}
