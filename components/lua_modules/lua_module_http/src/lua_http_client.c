/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Bounded synchronous HTTP transport. No callback invokes the Lua interpreter.
#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include "lua_http_client.h"
#include "claw_http_policy.h"
#include "claw_utils_file.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "lauxlib.h"

#define HTTP_GUARD_MT "http.request_resources"
#define HTTP_MAX_URL_BYTES 4096
#define HTTP_MAX_HEADER_BYTES 8192
#define HTTP_MAX_BODY_BYTES (256 * 1024)
#define HTTP_DEFAULT_BODY_BYTES (64 * 1024)
#define HTTP_DEFAULT_FILE_BYTES (8 * 1024 * 1024)
#define HTTP_DEFAULT_TIMEOUT_MS 15000
#define HTTP_MAX_BUFFERED_TIMEOUT_MS 120000
#define HTTP_MAX_IO_TIMEOUT_MS 120000
#define HTTP_MAX_REDIRECTS 5

typedef struct {
    lua_State *L;
    esp_http_client_handle_t client;
    esp_http_client_config_t config;
    claw_lua_buffer_handle_t body;
    claw_lua_buffer_handle_t headers;
    FILE *file;
    size_t body_size, header_size, limit;
    bool follow_redirects, redirect_body, owns_temp;
    int status;
    int64_t deadline;
    int io_timeout_ms;
    const char *error_code;
    const char *error_message;
    char current_url[HTTP_MAX_URL_BYTES];
    char redirect[HTTP_MAX_URL_BYTES];
    char temporary[CLAW_LUA_JOB_PATH_SIZE + 48];
} http_request_t;

static void http_dispose(http_request_t *request)
{
    if (request->client) {
        esp_http_client_cleanup(request->client);
        request->client = NULL;
    }
    if (request->file) {
        fclose(request->file);
        request->file = NULL;
    }
    if (request->owns_temp) {
        unlink(request->temporary);
        request->owns_temp = false;
    }
}

static int http_close(lua_State *L)
{
    http_dispose(lua_touserdata(L, 1));
    return 0;
}

static void http_error(http_request_t *request, const char *code, const char *message)
{
    if (!request->error_code) {
        request->error_code = code;
        request->error_message = message;
    }
}

static void http_check_deadline(http_request_t *request, int64_t now)
{
    if (now >= request->deadline) {
        http_error(request, "timeout", "HTTP deadline exceeded");
    } else if (claw_lua_runtime_stop_requested(request->L)) {
        http_error(request, "cancelled", "HTTP execution stopped");
    }
}

static int http_io_timeout(const http_request_t *request, int64_t now)
{
    int64_t remaining_ms = (request->deadline - now + 999) / 1000;
    if (remaining_ms < 1) {
        return 1;
    }
    return remaining_ms < request->io_timeout_ms ? (int)remaining_ms : request->io_timeout_ms;
}

static bool http_redirect_status(int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

static bool http_append(claw_lua_buffer_handle_t buffer, size_t *used, const void *data, size_t length, size_t limit)
{
    if (length > limit - *used) {
        return false;
    }
    size_t needed = *used + length;
    if (needed > claw_lua_buffer_capacity(buffer)) {
        size_t capacity = claw_lua_buffer_capacity(buffer);
        capacity = capacity ? capacity * 2 : 1024;
        if (capacity < needed) {
            capacity = needed;
        }
        if (capacity > limit) {
            capacity = limit;
        }
        if (claw_lua_buffer_resize(buffer, capacity) != ESP_OK) {
            return false;
        }
    }
    if (length) {
        memcpy((char *)claw_lua_buffer_data(buffer) + *used, data, length);
    }
    *used = needed;
    return true;
}

static esp_err_t http_event(esp_http_client_event_t *event)
{
    http_request_t *request = event->user_data;
    if (!request) {
        return ESP_OK;
    }
    // Ignore close/disconnect notifications, including those emitted recursively by close.
    if (event->event_id != HTTP_EVENT_ON_HEADER && event->event_id != HTTP_EVENT_ON_HEADERS_COMPLETE && event->event_id != HTTP_EVENT_ON_DATA) {
        return ESP_OK;
    }
    http_check_deadline(request, esp_timer_get_time());
    if (request->error_code) {
        esp_http_client_close(event->client);
        return ESP_FAIL;
    }
    if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key && event->header_value) {
        size_t key_length = strlen(event->header_key) + 1;
        size_t value_length = strlen(event->header_value) + 1;
        size_t remaining = HTTP_MAX_HEADER_BYTES - request->header_size;
        if (key_length > remaining || value_length > remaining - key_length) {
            http_error(request, "response_too_large", "HTTP response headers exceed the 8 KiB header limit");
        } else if (!http_append(request->headers, &request->header_size, event->header_key, key_length, HTTP_MAX_HEADER_BYTES) ||
                   !http_append(request->headers, &request->header_size, event->header_value, value_length, HTTP_MAX_HEADER_BYTES)) {
            http_error(request, "no_memory", "HTTP response header allocation budget exceeded");
        }
        if (!strcasecmp(event->header_key, "Location")) {
            if (strlen(event->header_value) >= sizeof(request->redirect)) {
                http_error(request, "invalid_redirect", "redirect URL exceeds limit");
            } else {
                strcpy(request->redirect, event->header_value);
            }
        }
    } else if (event->event_id == HTTP_EVENT_ON_HEADERS_COMPLETE) {
        request->status = esp_http_client_get_status_code(event->client);
        request->redirect_body = request->follow_redirects && http_redirect_status(request->status) && request->redirect[0];
    } else if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
        size_t length = (size_t)event->data_len;
        if (length > request->limit - request->body_size) {
            http_error(request, "response_too_large", "HTTP body exceeds max_bytes");
        } else if (request->redirect_body) {
            request->body_size += length;    // Discard the intermediate body, still bounded.
        } else if (request->file) {
            if (fwrite(event->data, 1, length, request->file) != length) {
                http_error(request, "file_write_failed", "HTTP response file write failed");
            } else {
                request->body_size += length;
            }
        } else if (!http_append(request->body, &request->body_size, event->data, length, request->limit)) {
            http_error(request, "no_memory", "HTTP response allocation budget exceeded");
        }
    }
    if (request->error_code) {
        esp_http_client_close(event->client);
        return ESP_FAIL;
    }
    esp_http_client_set_timeout_ms(event->client, http_io_timeout(request, esp_timer_get_time()));
    return ESP_OK;
}

static const char *http_string(lua_State *L, int options, const char *field, bool required)
{
    lua_pushstring(L, field); lua_rawget(L, options);
    if (lua_isnil(L, -1) && !required) {
        lua_pop(L, 1);
        return NULL;
    }
    luaL_checktype(L, -1, LUA_TSTRING);
    size_t length;
    const char *value = luaL_checklstring(L, -1, &length);
    luaL_argcheck(L, strlen(value) == length, options, "text contains a NUL byte");
    lua_pop(L, 1);
    return value;
}

static size_t http_integer(lua_State *L, int options, const char *field, size_t fallback, size_t maximum)
{
    lua_pushstring(L, field); lua_rawget(L, options);
    int valid = 1;
    lua_Integer value = lua_isnil(L, -1) ? (lua_Integer)fallback : lua_tointegerx(L, -1, &valid);
    lua_pop(L, 1);
    luaL_argcheck(L, valid && value > 0 && (uint64_t)value <= maximum, options,
                  lua_pushfstring(L, "HTTP %s must be in 1..%I", field, (lua_Integer)maximum));
    return (size_t)value;
}

static esp_http_client_method_t http_method(lua_State *L, int options)
{
    const char *name = http_string(L, options, "method", false);
    if (!name) {
        return HTTP_METHOD_GET;
    }
    static const struct {
        const char *name;
        esp_http_client_method_t method;
    } methods[] = {
        {"GET", HTTP_METHOD_GET}, {"POST", HTTP_METHOD_POST}, {"PUT", HTTP_METHOD_PUT},
        {"PATCH", HTTP_METHOD_PATCH}, {"DELETE", HTTP_METHOD_DELETE}, {"HEAD", HTTP_METHOD_HEAD},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i) {
        if (!strcasecmp(name, methods[i].name)) {
            return methods[i].method;
        }
    }
    luaL_argerror(L, options, "method must be GET/POST/PUT/PATCH/DELETE/HEAD");
    return HTTP_METHOD_GET;
}

static bool http_headers(lua_State *L, int index, esp_http_client_handle_t client, bool *custom)
{
    if (lua_isnil(L, index)) {
        return true;
    }
    luaL_checktype(L, index, LUA_TTABLE);
    size_t bytes = 0;
    lua_pushnil(L);
    while (lua_next(L, index)) {
        luaL_checktype(L, -2, LUA_TSTRING); luaL_checktype(L, -1, LUA_TSTRING);
        size_t key_length, value_length;
        const char *key = lua_tolstring(L, -2, &key_length), *value = lua_tolstring(L, -1, &value_length);
        luaL_argcheck(L, key_length && strlen(key) == key_length && strlen(value) == value_length &&
                      !strpbrk(key, "\r\n: ") && !strpbrk(value, "\r\n"), index, "invalid HTTP header");
        luaL_argcheck(L, strcasecmp(key, "Host") && strcasecmp(key, "Content-Length") && strcasecmp(key, "Transfer-Encoding"), index, "transport-owned header");
        bytes += key_length + value_length;
        luaL_argcheck(L, bytes <= HTTP_MAX_HEADER_BYTES, index, "request headers exceed budget");
        *custom = true;
        if (client && esp_http_client_set_header(client, key, value) != ESP_OK) {
            lua_pop(L, 2);
            return false;
        }
        lua_pop(L, 1);
    }
    return true;
}

int lua_http_request_with_policy(lua_State *L, int options, const char *allowlist, bool follow_redirects)
{
    options = lua_absindex(L, options);
    luaL_checktype(L, options, LUA_TTABLE);
    const char *url = http_string(L, options, "url", true);
    if (!claw_http_url_allowed(url, allowlist)) {
        return claw_lua_module_error(L, "host_denied", "URL host is not permitted by the configured HTTP policy");
    }
    luaL_argcheck(L, strlen(url) < HTTP_MAX_URL_BYTES, options, "URL exceeds limit");
    const char *output = http_string(L, options, "output_path", false);
    if (output && (strlen(output) >= CLAW_LUA_JOB_PATH_SIZE || !claw_lua_runtime_path_access(L, output, true, false))) {
        return claw_lua_module_error(L, "path_denied", "HTTP output_path is outside writable storage");
    }
    esp_http_client_method_t method = http_method(L, options);
    uint32_t timeout = (uint32_t)http_integer(L, options, "timeout_ms", HTTP_DEFAULT_TIMEOUT_MS,
                                              output ? INT32_MAX : HTTP_MAX_BUFFERED_TIMEOUT_MS);
    int io_timeout = (int)http_integer(L, options, "io_timeout_ms", HTTP_MAX_IO_TIMEOUT_MS, HTTP_MAX_IO_TIMEOUT_MS);
    size_t maximum = http_integer(L, options, "max_bytes", output ? HTTP_DEFAULT_FILE_BYTES : HTTP_DEFAULT_BODY_BYTES, output ? INT32_MAX : HTTP_MAX_BODY_BYTES);
    lua_getfield(L, options, "body");
    size_t body_length = 0;
    const char *body = lua_isnil(L, -1) ? NULL : luaL_checklstring(L, -1, &body_length);
    luaL_argcheck(L, body_length <= HTTP_MAX_BODY_BYTES && (!body_length || (method != HTTP_METHOD_GET && method != HTTP_METHOD_HEAD)), options, "invalid or oversized request body");
    lua_getfield(L, options, "headers");
    int headers = lua_gettop(L);
    bool custom_headers = false;
    http_headers(L, headers, NULL, &custom_headers); // Validate completely before creating resources or issuing a request.
    int64_t now = esp_timer_get_time();
    timeout = claw_lua_runtime_remaining_ms(L, timeout);
    if (!timeout) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    // Close-only on purpose: emergency collections skip finalizers, so a __gc guard would pin
    // its multi-KiB request state once the shared budget is exhausted. lua_toclose always disposes it.
    if (luaL_newmetatable(L, HTTP_GUARD_MT)) {
        lua_pushcfunction(L, http_close); lua_setfield(L, -2, "__close");
    }
    http_request_t *request = lua_newuserdatauv(L, sizeof(*request), 2);
    memset(request, 0, sizeof(*request));
    lua_pushvalue(L, -2); lua_setmetatable(L, -2); lua_remove(L, -2);
    int guard = lua_gettop(L);
    lua_toclose(L, guard);
    request->L = L; request->follow_redirects = follow_redirects; request->limit = maximum;
    request->deadline = now + (int64_t)timeout * 1000;
    request->io_timeout_ms = io_timeout;
    strcpy(request->current_url, url);
    request->body = claw_lua_buffer_new(L); lua_setiuservalue(L, guard, 1);
    request->headers = claw_lua_buffer_new(L); lua_setiuservalue(L, guard, 2);
    if (output) {
        snprintf(request->temporary, sizeof(request->temporary), "%s.lua-%08lx.part", output, (unsigned long)esp_random());
        request->file = claw_utils_file_create_exclusive(request->temporary);
        if (!request->file) {
            http_error(request, "file_open_failed", "cannot create HTTP temporary output file");
        } else {
            request->owns_temp = true;
        }
    }
    request->config.url = url; request->config.method = method;
    request->config.event_handler = http_event; request->config.user_data = request;
    request->config.timeout_ms = http_io_timeout(request, now);
    request->config.buffer_size = 4096;
    request->config.crt_bundle_attach = esp_crt_bundle_attach;
    request->config.disable_auto_redirect = true;
    if (!request->error_code) {
        request->client = esp_http_client_init(&request->config);
    }
    if (!request->client) {
        http_error(request, "no_memory", "cannot create HTTP client");
    }
    if (!request->error_code && !http_headers(L, headers, request->client, &custom_headers)) {
        http_error(request, "no_memory", "cannot set request headers");
    }
    if (!request->error_code && body && esp_http_client_set_post_field(request->client, body, (int)body_length) != ESP_OK) {
        http_error(request, "invalid_request", "cannot set request body");
    }
    for (unsigned hop = 0; !request->error_code; ++hop) {
        now = esp_timer_get_time();
        http_check_deadline(request, now);
        if (request->error_code) {
            break;
        }
        esp_http_client_set_timeout_ms(request->client, http_io_timeout(request, now));
        request->body_size = request->header_size = 0; request->redirect[0] = '\0'; request->redirect_body = false;
        esp_err_t err = esp_http_client_perform(request->client);
        http_check_deadline(request, esp_timer_get_time());
        if (err != ESP_OK) {
            http_error(request, "transport_error", esp_err_to_name(err));
        }
        if (request->error_code || !request->redirect_body) {
            break;
        }
        if (hop == HTTP_MAX_REDIRECTS) {
            http_error(request, "redirect_limit", "too many HTTP redirects");
            break;
        }
        // A Lua-owned temporary string keeps the absolute target off the task stack.
        char *next = lua_newuserdatauv(L, HTTP_MAX_URL_BYTES, 0);
        bool valid = claw_http_resolve_redirect(request->current_url, request->redirect, next, HTTP_MAX_URL_BYTES) && claw_http_url_allowed(next, allowlist);
        if (valid && (custom_headers || body_length)) {
            valid = claw_http_same_origin(request->current_url, next);
        }
        if (!valid) {
            lua_pop(L, 1);
            http_error(request, "redirect_denied", "redirect is outside the allowed host/origin policy");
            break;
        }
        strcpy(request->current_url, next);
        err = esp_http_client_set_url(request->client, next);
        if (err == ESP_OK && method != HTTP_METHOD_HEAD && (request->status == 303 ||
                                                            ((request->status == 301 || request->status == 302) && method == HTTP_METHOD_POST))) {
            method = HTTP_METHOD_GET; body_length = 0;
            err = esp_http_client_set_method(request->client, method);
            if (err == ESP_OK) {
                err = esp_http_client_set_post_field(request->client, NULL, 0);
            }
        }
        lua_pop(L, 1);
        if (err != ESP_OK) {
            http_error(request, "invalid_redirect", "cannot apply redirect URL");
        }
    }
    if (request->client) {
        esp_http_client_cleanup(request->client);
        request->client = NULL;
    }
    if (request->file) {
        if (fflush(request->file) || fsync(fileno(request->file))) {
            http_error(request, "file_write_failed", "cannot flush HTTP response file");
        }
        if (fclose(request->file)) {
            http_error(request, "file_write_failed", "cannot close HTTP response file");
        }
        request->file = NULL;
    }
    http_check_deadline(request, esp_timer_get_time());
    if (!request->error_code && output) {
        if (rename(request->temporary, output)) {
            http_error(request, "file_commit_failed", "cannot commit HTTP response; existing destination was preserved");
        } else {
            request->owns_temp = false;
        }
    }
    http_dispose(request);
    if (request->error_code) {
        claw_lua_buffer_release(request->body); claw_lua_buffer_release(request->headers);
        claw_lua_runtime_check_interrupt(L);
        return claw_lua_module_error(L, request->error_code, request->error_message);
    }
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, request->status); lua_setfield(L, -2, "status");
    lua_pushinteger(L, (lua_Integer)request->body_size); lua_setfield(L, -2, "bytes");
    if (output) {
        lua_pushstring(L, output);
        lua_setfield(L, -2, "output_path");
    } else {
        lua_pushlstring(L, claw_lua_buffer_data(request->body), request->body_size);
        lua_setfield(L, -2, "body");
    }
    claw_lua_buffer_release(request->body);
    claw_lua_json_new_array(L);
    const char *pairs = claw_lua_buffer_data(request->headers);
    for (size_t offset = 0, ordinal = 1; offset < request->header_size; ++ordinal) {
        const char *name = pairs + offset; offset += strlen(name) + 1;
        const char *value = pairs + offset; offset += strlen(value) + 1;
        lua_createtable(L, 0, 2);
        lua_pushstring(L, name); lua_setfield(L, -2, "name");
        lua_pushstring(L, value); lua_setfield(L, -2, "value");
        lua_rawseti(L, -2, (lua_Integer)ordinal);
    }
    lua_setfield(L, -2, "headers");
    claw_lua_buffer_release(request->headers);
    return 1;
}
