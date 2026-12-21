/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "image_gen_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_wait.h"
#include "claw_task.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"

#define IMAGE_GEN_TASK_MT            "image_gen.task"
#define IMAGE_GEN_WORKER_STACK_BYTES 10240U
#define IMAGE_GEN_WORKER_PRIORITY    4U

typedef enum {
    IMAGE_GEN_TASK_RUNNING = 0,
    IMAGE_GEN_TASK_DONE,
    IMAGE_GEN_TASK_FAILED,
    IMAGE_GEN_TASK_CANCELLED,
} image_gen_task_state_t;

typedef struct image_gen_task image_gen_task_t;

struct lua_image_gen_t {
    SemaphoreHandle_t mutex;
    SemaphoreHandle_t idle_sem;
    image_gen_runtime_handle_t current;
    image_gen_runtime_handle_t active;
    image_gen_task_t *active_task;
    bool shutting_down;
};

struct image_gen_task {
    SemaphoreHandle_t mutex;
    int refcount;
    lua_image_gen_handle_t module;
    image_gen_runtime_handle_t runtime_ref;
    image_gen_runtime_t call;
    char *prompt;
    char *output_path;
    char *image_path;
    char *mask_path;
    char *size;
    char *quality;
    char *format;
    char *response_format;
    char *background;
    uint32_t timeout_ms;
    size_t max_output_bytes;
    int64_t started_us;
    int64_t finished_us;
    int64_t deadline_us;
    image_gen_task_state_t state;
    bool cancel_requested;
    size_t bytes_written;
    image_gen_result_t result;
    image_gen_error_t error;
    claw_lua_waker_handle_t waiter;
};

typedef struct {
    claw_lua_guard_t guard;
    image_gen_task_t *task;
} image_gen_task_ud_t;

/* --- Task lifecycle and synchronization --- */

static const char *task_state_name(image_gen_task_state_t state)
{
    switch (state) {
    case IMAGE_GEN_TASK_RUNNING:
        return "running";
    case IMAGE_GEN_TASK_DONE:
        return "done";
    case IMAGE_GEN_TASK_FAILED:
        return "failed";
    case IMAGE_GEN_TASK_CANCELLED:
        return "cancelled";
    default:
        return "failed";
    }
}

static void task_destroy(image_gen_task_t *task)
{
    if (!task) {
        return;
    }
    if (task->waiter) {
        claw_lua_waker_release(task->waiter);
        task->waiter = NULL;
    }
    image_gen_result_clear(&task->result);
    image_gen_error_clear(&task->error);
    free(task->prompt);
    free(task->output_path);
    free(task->image_path);
    free(task->mask_path);
    free(task->size);
    free(task->quality);
    free(task->format);
    free(task->response_format);
    free(task->background);
    if (task->mutex) {
        vSemaphoreDelete(task->mutex);
        task->mutex = NULL;
    }
    free(task);
}

static void task_retain(image_gen_task_t *task)
{
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    task->refcount++;
    xSemaphoreGive(task->mutex);
}

static void task_release(image_gen_task_t *task)
{
    if (!task) {
        return;
    }
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    int remaining = --task->refcount;
    xSemaphoreGive(task->mutex);
    if (remaining == 0) {
        task_destroy(task);
    }
}

static void task_cancel(image_gen_task_t *task)
{
    if (!task) {
        return;
    }
    claw_lua_waker_handle_t wake = NULL;
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    task->cancel_requested = true;
    if (task->state == IMAGE_GEN_TASK_RUNNING) {
        task->state = IMAGE_GEN_TASK_CANCELLED;
        task->finished_us = esp_timer_get_time();
        if (task->waiter) {
            wake = task->waiter;
            claw_lua_waker_retain(wake);
        }
    }
    xSemaphoreGive(task->mutex);

    if (wake) {
        claw_lua_waker_wake(wake);
        claw_lua_waker_release(wake);
    }
}

static uint32_t task_remaining_ms(void *ctx, uint32_t maximum)
{
    image_gen_task_t *task = ctx;
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    bool stopped = task->cancel_requested;
    int64_t deadline_us = task->deadline_us;
    xSemaphoreGive(task->mutex);

    if (stopped) {
        return 0;
    }
    int64_t left_us = deadline_us - esp_timer_get_time();
    if (left_us <= 0) {
        return 0;
    }
    uint32_t rem_ms = (uint32_t)((left_us + 999) / 1000);
    return rem_ms < maximum ? rem_ms : maximum;
}

static bool task_stop_requested(void *ctx)
{
    image_gen_task_t *task = ctx;
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    bool stopped = task->cancel_requested;
    xSemaphoreGive(task->mutex);
    return stopped;
}

static void task_on_progress(void *ctx, size_t bytes)
{
    image_gen_task_t *task = ctx;
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    if (task->state == IMAGE_GEN_TASK_RUNNING) {
        task->bytes_written = bytes;
    }
    xSemaphoreGive(task->mutex);
}

static void image_gen_worker(void *arg)
{
    image_gen_task_t *task = arg;
    image_gen_request_t req = {
        .prompt = task->prompt,
        .output_path = task->output_path,
        .image_path = task->image_path,
        .mask_path = task->mask_path,
        .size = task->size,
        .quality = task->quality,
        .format = task->format,
        .response_format = task->response_format,
        .background = task->background,
        .timeout_ms = task->timeout_ms,
        .max_output_bytes = task->max_output_bytes,
    };

    image_gen_result_t res = {0};
    image_gen_error_t err = {0};
    esp_err_t rc = image_gen_runtime_execute(&task->call, &req, &res, &err);

    claw_lua_waker_handle_t wake = NULL;
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    if (task->state == IMAGE_GEN_TASK_RUNNING) {
        if (rc == ESP_OK && !task->cancel_requested) {
            task->result = res;
            memset(&res, 0, sizeof(res));
            task->bytes_written = task->result.bytes;
            task->state = IMAGE_GEN_TASK_DONE;
        } else if (task->cancel_requested) {
            task->state = IMAGE_GEN_TASK_CANCELLED;
        } else {
            task->error = err;
            memset(&err, 0, sizeof(err));
            task->state = IMAGE_GEN_TASK_FAILED;
        }
        task->finished_us = esp_timer_get_time();
        if (task->waiter) {
            wake = task->waiter;
            claw_lua_waker_retain(wake);
        }
    }
    xSemaphoreGive(task->mutex);

    image_gen_result_clear(&res);
    image_gen_error_clear(&err);

    if (wake) {
        claw_lua_waker_wake(wake);
        claw_lua_waker_release(wake);
    }

    lua_image_gen_handle_t module = task->module;
    image_gen_runtime_handle_t runtime_ref = task->runtime_ref;
    xSemaphoreTake(module->mutex, portMAX_DELAY);
    bool obsolete = (runtime_ref != module->current);
    module->active = NULL;
    module->active_task = NULL;
    bool notify_shutdown = module->shutting_down;
    xSemaphoreGive(module->mutex);

    if (obsolete) {
        image_gen_runtime_delete(runtime_ref);
    }

    task_release(task);

    if (notify_shutdown) {
        xSemaphoreGive(module->idle_sem);
    }
    claw_task_delete(NULL);
}

/* --- Wait source adapter for wait.any() --- */

static bool task_wait_ready(void *ctx)
{
    image_gen_task_t *task = ctx;
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    bool ready = (task->state != IMAGE_GEN_TASK_RUNNING);
    xSemaphoreGive(task->mutex);
    return ready;
}

static void task_wait_bind(void *ctx, claw_lua_wait_node_t *node)
{
    image_gen_task_t *task = ctx;
    claw_lua_waker_handle_t prev = NULL;
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    prev = task->waiter;
    task->waiter = node->waker;
    if (task->waiter) {
        claw_lua_waker_retain(task->waiter);
    }
    xSemaphoreGive(task->mutex);
    if (prev) {
        claw_lua_waker_release(prev);
    }
}

static void task_wait_unbind(void *ctx, claw_lua_wait_node_t *node)
{
    image_gen_task_t *task = ctx;
    claw_lua_waker_handle_t old = NULL;
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    if (task->waiter == node->waker) {
        old = task->waiter;
        task->waiter = NULL;
    }
    xSemaphoreGive(task->mutex);
    if (old) {
        claw_lua_waker_release(old);
    }
}

static const claw_lua_wait_ops_t s_task_wait_ops = {
    .ready = task_wait_ready,
    .bind = task_wait_bind,
    .unbind = task_wait_unbind,
};

static bool task_wait_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    image_gen_task_ud_t *ud = luaL_testudata(L, index, IMAGE_GEN_TASK_MT);
    if (!ud || !ud->task) {
        return false;
    }
    out->ops = &s_task_wait_ops;
    out->ctx = ud->task;
    return true;
}

static const claw_lua_wait_adapter_t s_task_wait_adapter = {
    .get_source = task_wait_get_source,
};

/* --- Lua argument validation --- */

static const char *check_required_string(lua_State *L, int table_idx, const char *key,
                                         size_t max_len, const char *err_msg)
{
    lua_getfield(L, table_idx, key);
    if (lua_type(L, -1) != LUA_TSTRING) {
        luaL_argerror(L, table_idx, err_msg);
    }
    size_t len = 0;
    const char *val = lua_tolstring(L, -1, &len);
    luaL_argcheck(L, len > 0 && len <= max_len && strlen(val) == len, table_idx, err_msg);
    lua_pop(L, 1);
    return val;
}

static const char *check_optional_string(lua_State *L, int table_idx, const char *key,
                                         size_t max_len, const char *err_msg)
{
    lua_getfield(L, table_idx, key);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return NULL;
    }
    if (lua_type(L, -1) != LUA_TSTRING) {
        luaL_argerror(L, table_idx, err_msg);
    }
    size_t len = 0;
    const char *val = lua_tolstring(L, -1, &len);
    luaL_argcheck(L, len > 0 && len <= max_len && strlen(val) == len, table_idx, err_msg);
    lua_pop(L, 1);
    return val;
}

static uint32_t check_optional_uint(lua_State *L, int table_idx, const char *key,
                                    uint32_t min_val, uint32_t max_val, const char *err_msg)
{
    lua_getfield(L, table_idx, key);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return 0;
    }
    int isnum = 0;
    lua_Integer v = lua_tointegerx(L, -1, &isnum);
    luaL_argcheck(L, isnum && v >= (lua_Integer)min_val && v <= (lua_Integer)max_val, table_idx, err_msg);
    lua_pop(L, 1);
    return (uint32_t)v;
}

static void check_allowed_keys(lua_State *L, int table_idx)
{
    static const char *const allowed_keys[] = {
        "prompt", "output_path", "image", "mask", "size", "quality",
        "format", "response_format", "background", "timeout_ms", "max_bytes",
    };
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            lua_pop(L, 2);
            luaL_argerror(L, table_idx, "option keys must be strings");
        }
        const char *key = lua_tostring(L, -2);
        bool allowed = false;
        for (size_t i = 0; i < sizeof(allowed_keys) / sizeof(allowed_keys[0]); ++i) {
            if (strcmp(key, allowed_keys[i]) == 0) {
                allowed = true;
                break;
            }
        }
        lua_pop(L, 1);
        if (!allowed) {
            lua_pop(L, 1);
            luaL_argerror(L, table_idx, "unknown option key");
        }
    }
}

static bool dup_optional(const char *src, char **dst)
{
    *dst = NULL;
    if (!src) {
        return true;
    }
    *dst = strdup(src);
    return (*dst != NULL);
}

static void parse_request_opts(lua_State *L, int table_idx, image_gen_request_t *req)
{
    memset(req, 0, sizeof(*req));
    luaL_checktype(L, table_idx, LUA_TTABLE);
    check_allowed_keys(L, table_idx);

    req->prompt = check_required_string(L, table_idx, "prompt", IMAGE_GEN_MAX_PROMPT_BYTES,
                                        "prompt must be 1..16384 bytes without NUL");
    req->output_path = check_required_string(L, table_idx, "output_path", CLAW_LUA_JOB_PATH_SIZE - 1,
                                             "output_path must be a non-empty path without NUL");
    req->image_path = check_optional_string(L, table_idx, "image", CLAW_LUA_JOB_PATH_SIZE - 1,
                                            "image must be a non-empty path without NUL");
    req->mask_path = check_optional_string(L, table_idx, "mask", CLAW_LUA_JOB_PATH_SIZE - 1,
                                           "mask must be a non-empty path without NUL");
    if (req->mask_path && !req->image_path) {
        luaL_argerror(L, table_idx, "mask requires image");
    }
    req->size = check_optional_string(L, table_idx, "size", IMAGE_GEN_MAX_OPTION_BYTES,
                                      "size must be 1..32 bytes without NUL");
    req->quality = check_optional_string(L, table_idx, "quality", IMAGE_GEN_MAX_OPTION_BYTES,
                                         "quality must be 1..32 bytes without NUL");
    req->format = check_optional_string(L, table_idx, "format", IMAGE_GEN_MAX_OPTION_BYTES,
                                        "format must be jpeg, png, or webp");
    if (req->format && strcmp(req->format, "jpeg") != 0 && strcmp(req->format, "png") != 0 &&
            strcmp(req->format, "webp") != 0) {
        luaL_argerror(L, table_idx, "format must be jpeg, png, or webp");
    }
    req->response_format = check_optional_string(L, table_idx, "response_format", IMAGE_GEN_MAX_OPTION_BYTES,
                                                 "response_format must be b64_json or url");
    if (req->response_format && strcmp(req->response_format, "b64_json") != 0 &&
            strcmp(req->response_format, "url") != 0) {
        luaL_argerror(L, table_idx, "response_format must be b64_json or url");
    }
    req->background = check_optional_string(L, table_idx, "background", IMAGE_GEN_MAX_OPTION_BYTES,
                                            "background must be 1..32 bytes without NUL");
    req->timeout_ms = check_optional_uint(L, table_idx, "timeout_ms", 1, IMAGE_GEN_MAX_TIMEOUT_MS,
                                          "timeout_ms must be 1..300000");
    req->max_output_bytes = check_optional_uint(L, table_idx, "max_bytes", 1, IMAGE_GEN_DEFAULT_MAX_OUTPUT_BYTES,
                                                "max_bytes must be 1..8388608");
}

/* --- Task userdata methods --- */

static void task_ud_close_internal(image_gen_task_ud_t *ud)
{
    if (!ud) {
        return;
    }
    claw_lua_guard_detach(&ud->guard);
    image_gen_task_t *task = ud->task;
    ud->task = NULL;
    if (task) {
        task_cancel(task);
        task_release(task);
    }
}

static void task_guard_release(claw_lua_guard_t *guard)
{
    image_gen_task_ud_t *ud = (image_gen_task_ud_t *)((char *)guard - offsetof(image_gen_task_ud_t, guard));
    task_ud_close_internal(ud);
}

static image_gen_task_t *check_open_task(lua_State *L, int idx)
{
    image_gen_task_ud_t *ud = luaL_checkudata(L, idx, IMAGE_GEN_TASK_MT);
    if (!ud->task) {
        luaL_error(L, "image_gen task is closed");
    }
    return ud->task;
}

static int push_task_outcome(lua_State *L, image_gen_task_t *task)
{
    xSemaphoreTake(task->mutex, portMAX_DELAY);
    image_gen_task_state_t state = task->state;
    xSemaphoreGive(task->mutex);

    if (state == IMAGE_GEN_TASK_CANCELLED) {
        return claw_lua_module_error(L, "cancelled", "image generation cancelled");
    }
    if (state != IMAGE_GEN_TASK_DONE) {
        /* Terminal state: error fields are immutable once state != RUNNING. */
        const char *code = task->error.code ? task->error.code : "provider_error";
        const char *msg = task->error.message ? task->error.message : "image generation failed";
        return claw_lua_module_error(L, code, msg);
    }

    lua_createtable(L, 0, 6);
    lua_pushstring(L, task->output_path);
    lua_setfield(L, -2, "path");
    lua_pushstring(L, task->result.mime_type);
    lua_setfield(L, -2, "mime_type");
    lua_pushinteger(L, (lua_Integer)task->result.bytes);
    lua_setfield(L, -2, "bytes");
    if (task->result.width > 0 && task->result.height > 0) {
        lua_pushinteger(L, (lua_Integer)task->result.width);
        lua_setfield(L, -2, "width");
        lua_pushinteger(L, (lua_Integer)task->result.height);
        lua_setfield(L, -2, "height");
    }
    if (task->result.revised_prompt) {
        lua_pushstring(L, task->result.revised_prompt);
        lua_setfield(L, -2, "revised_prompt");
    }
    return 1;
}

static int l_task_status(lua_State *L)
{
    image_gen_task_t *task = check_open_task(L, 1);

    xSemaphoreTake(task->mutex, portMAX_DELAY);
    image_gen_task_state_t state = task->state;
    int64_t started_us = task->started_us;
    int64_t end_us = (state == IMAGE_GEN_TASK_RUNNING) ? esp_timer_get_time() : task->finished_us;
    size_t bytes = task->bytes_written;
    xSemaphoreGive(task->mutex);

    int64_t elapsed_ms = (end_us > started_us) ? (end_us - started_us) / 1000 : 0;

    lua_createtable(L, 0, 3);
    lua_pushstring(L, task_state_name(state));
    lua_setfield(L, -2, "state");
    lua_pushinteger(L, (lua_Integer)elapsed_ms);
    lua_setfield(L, -2, "elapsed_ms");
    lua_pushinteger(L, (lua_Integer)bytes);
    lua_setfield(L, -2, "bytes");
    return 1;
}

static int l_task_wait(lua_State *L)
{
    image_gen_task_t *task = check_open_task(L, 1);
    const claw_lua_wait_source_t source = {
        .ops = &s_task_wait_ops,
        .ctx = task,
    };

    claw_lua_wait_result_t wr = claw_lua_wait_one_try(L, &source, CLAW_LUA_WAIT_INFINITE);
    if (wr == CLAW_LUA_WAIT_STOPPED) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    return push_task_outcome(L, task);
}

static int l_task_cancel(lua_State *L)
{
    image_gen_task_t *task = check_open_task(L, 1);
    task_cancel(task);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_task_close(lua_State *L)
{
    image_gen_task_ud_t *ud = luaL_checkudata(L, 1, IMAGE_GEN_TASK_MT);
    task_ud_close_internal(ud);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_task_gc(lua_State *L)
{
    image_gen_task_ud_t *ud = luaL_testudata(L, 1, IMAGE_GEN_TASK_MT);
    if (ud) {
        task_ud_close_internal(ud);
    }
    return 0;
}

/* --- Task creation and top-level Lua API --- */

static int start_task_userdata(lua_State *L, bool *out_started)
{
    *out_started = false;
    lua_image_gen_handle_t module = claw_lua_module_context(L, "image_gen");
    image_gen_request_t req;
    parse_request_opts(L, 1, &req);

    if (!claw_lua_runtime_path_access(L, req.output_path, true, false)) {
        return claw_lua_module_error(L, "path_denied", "output_path must be in writable DATA storage");
    }
    if (req.image_path && !claw_lua_runtime_path_access(L, req.image_path, false, false)) {
        return claw_lua_module_error(L, "path_denied", "image must be in permitted storage");
    }
    if (req.mask_path && !claw_lua_runtime_path_access(L, req.mask_path, false, false)) {
        return claw_lua_module_error(L, "path_denied", "mask must be in permitted storage");
    }

    if (!claw_lua_runtime_remaining_ms(L, IMAGE_GEN_MAX_TIMEOUT_MS)) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }

    /* Allocate userdata before touching native resources so Lua OOM cannot leak task or busy admission. */
    image_gen_task_ud_t *ud = lua_newuserdatauv(L, sizeof(*ud), 0);
    memset(ud, 0, sizeof(*ud));
    luaL_setmetatable(L, IMAGE_GEN_TASK_MT);

    image_gen_task_t *task = calloc(1, sizeof(*task));
    if (!task) {
        lua_pop(L, 1);
        return claw_lua_module_error(L, "no_memory", "out of memory allocating image_gen task");
    }
    task->mutex = xSemaphoreCreateMutex();
    if (!task->mutex ||
            !dup_optional(req.prompt, &task->prompt) ||
            !dup_optional(req.output_path, &task->output_path) ||
            !dup_optional(req.image_path, &task->image_path) ||
            !dup_optional(req.mask_path, &task->mask_path) ||
            !dup_optional(req.size, &task->size) ||
            !dup_optional(req.quality, &task->quality) ||
            !dup_optional(req.format, &task->format) ||
            !dup_optional(req.response_format, &task->response_format) ||
            !dup_optional(req.background, &task->background)) {
        lua_pop(L, 1);
        task_destroy(task);
        return claw_lua_module_error(L, "no_memory", "out of memory copying image_gen request");
    }

    /* Admission is serialized. Immutable configuration can be replaced while a task runs. */
    xSemaphoreTake(module->mutex, portMAX_DELAY);
    bool shutting_down = module->shutting_down;
    bool busy = (module->active != NULL);
    image_gen_runtime_handle_t runtime = module->current;
    if (!shutting_down && !busy && runtime) {
        module->active = runtime;
        module->active_task = task;
        task->call = *runtime;
        task->runtime_ref = runtime;
    }
    xSemaphoreGive(module->mutex);

    if (shutting_down || busy) {
        lua_pop(L, 1);
        task_destroy(task);
        return claw_lua_module_error(L, "busy", "another image generation request is running");
    }
    if (!runtime) {
        lua_pop(L, 1);
        task_destroy(task);
        return claw_lua_module_error(L, "not_configured", "image generation is not configured");
    }

    uint32_t target_timeout = req.timeout_ms ? req.timeout_ms : task->call.timeout_ms;
    uint32_t effective_timeout = claw_lua_runtime_remaining_ms(L, target_timeout);
    if (!effective_timeout) {
        lua_pop(L, 1);
        xSemaphoreTake(module->mutex, portMAX_DELAY);
        bool obsolete = (runtime != module->current);
        module->active = NULL;
        module->active_task = NULL;
        bool notify_shutdown = module->shutting_down;
        xSemaphoreGive(module->mutex);
        if (obsolete) {
            image_gen_runtime_delete(runtime);
        }
        task_destroy(task);
        if (notify_shutdown) {
            xSemaphoreGive(module->idle_sem);
        }
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }

    task->module = module;
    task->refcount = 2; /* Caller userdata + background worker */
    task->timeout_ms = effective_timeout;
    task->max_output_bytes = req.max_output_bytes;
    task->started_us = esp_timer_get_time();
    task->deadline_us = task->started_us + (int64_t)effective_timeout * 1000;
    task->state = IMAGE_GEN_TASK_RUNNING;
    task->call.timeout_ms = effective_timeout;
    task->call.remaining_ms = task_remaining_ms;
    task->call.stop_requested = task_stop_requested;
    task->call.on_progress = task_on_progress;
    task->call.execution_ctx = task;

    const claw_task_config_t task_cfg = {
        .name = "image_gen",
        .stack_size = IMAGE_GEN_WORKER_STACK_BYTES,
        .priority = IMAGE_GEN_WORKER_PRIORITY,
        .core_id = tskNO_AFFINITY,
        .stack_policy = CLAW_TASK_STACK_INTERNAL_ONLY, /* Writes FATFS on SPI flash */
    };
    if (claw_task_create(&task_cfg, image_gen_worker, task, NULL) != pdPASS) {
        lua_pop(L, 1);
        xSemaphoreTake(module->mutex, portMAX_DELAY);
        bool obsolete = (runtime != module->current);
        module->active = NULL;
        module->active_task = NULL;
        bool notify_shutdown = module->shutting_down;
        xSemaphoreGive(module->mutex);
        if (obsolete) {
            image_gen_runtime_delete(runtime);
        }
        task_destroy(task);
        if (notify_shutdown) {
            xSemaphoreGive(module->idle_sem);
        }
        return claw_lua_module_error(L, "no_memory", "failed to start image generation worker task");
    }

    ud->task = task;
    claw_lua_guard_attach(L, &ud->guard, IMAGE_GEN_TASK_MT, task_guard_release);
    *out_started = true;
    return 1;
}

static int l_info(lua_State *L)
{
    lua_image_gen_handle_t module = claw_lua_module_context(L, "image_gen");
    bool configured = false;
    bool busy = false;
    const char *backend = NULL;
    char model_buf[64] = {0};

    xSemaphoreTake(module->mutex, portMAX_DELAY);
    busy = (module->active != NULL);
    if (module->current) {
        configured = true;
        backend = image_gen_backend_name(module->current->backend);
        if (module->current->model) {
            snprintf(model_buf, sizeof(model_buf), "%s", module->current->model);
        }
    }
    xSemaphoreGive(module->mutex);

    lua_createtable(L, 0, 4);
    lua_pushboolean(L, configured);
    lua_setfield(L, -2, "configured");
    lua_pushboolean(L, busy);
    lua_setfield(L, -2, "busy");
    if (configured) {
        lua_pushstring(L, backend);
        lua_setfield(L, -2, "backend");
        lua_pushstring(L, model_buf);
        lua_setfield(L, -2, "model");
    }
    return 1;
}

static int l_start(lua_State *L)
{
    bool started = false;
    return start_task_userdata(L, &started);
}

static int l_generate(lua_State *L)
{
    bool started = false;
    int nret = start_task_userdata(L, &started);
    if (!started) {
        return nret;
    }
    lua_toclose(L, -1);
    image_gen_task_ud_t *ud = lua_touserdata(L, -1);
    const claw_lua_wait_source_t source = {
        .ops = &s_task_wait_ops,
        .ctx = ud->task,
    };

    claw_lua_wait_result_t wr = claw_lua_wait_one_try(L, &source, CLAW_LUA_WAIT_INFINITE);
    if (wr == CLAW_LUA_WAIT_STOPPED) {
        task_ud_close_internal(ud);
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    int out = push_task_outcome(L, ud->task);
    task_ud_close_internal(ud);
    return out;
}

static int image_gen_open(lua_State *L)
{
    static const luaL_Reg task_methods[] = {
        {"status", l_task_status},
        {"wait", l_task_wait},
        {"cancel", l_task_cancel},
        {"close", l_task_close},
        {"__close", l_task_gc},
        {"__gc", l_task_gc},
        {NULL, NULL},
    };
    if (luaL_newmetatable(L, IMAGE_GEN_TASK_MT)) {
        luaL_setfuncs(L, task_methods, 0);
        lua_pushvalue(L, -1);
        lua_setfield(L, -2, "__index");
        claw_lua_wait_register_metatable(L, -1, &s_task_wait_adapter);
    }
    lua_pop(L, 1);

    static const luaL_Reg functions[] = {
        {"info", l_info},
        {"generate", l_generate},
        {"start", l_start},
        {NULL, NULL},
    };
    luaL_newlib(L, functions);
    return 1;
}

static void image_gen_delete(void *ctx)
{
    lua_image_gen_handle_t module = ctx;
    if (!module) {
        return;
    }

    image_gen_task_t *active = NULL;
    bool wait_worker = false;
    if (module->mutex) {
        xSemaphoreTake(module->mutex, portMAX_DELAY);
        module->shutting_down = true;
        if (module->active_task) {
            active = module->active_task;
            task_retain(active);
            wait_worker = true;
        }
        xSemaphoreGive(module->mutex);
    }

    if (active) {
        task_cancel(active);
        task_release(active);
    }
    if (wait_worker && module->idle_sem) {
        xSemaphoreTake(module->idle_sem, portMAX_DELAY);
    }

    image_gen_runtime_delete(module->current);
    module->current = NULL;
    if (module->idle_sem) {
        vSemaphoreDelete(module->idle_sem);
        module->idle_sem = NULL;
    }
    if (module->mutex) {
        vSemaphoreDelete(module->mutex);
        module->mutex = NULL;
    }
    free(module);
}

esp_err_t lua_module_image_gen_configure(lua_image_gen_handle_t handle, const image_gen_config_t *config)
{
    if (!handle || !config || config->timeout_ms > (uint32_t)INT_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    image_gen_runtime_handle_t replacement = NULL;
    bool configured = (config->api_key && config->api_key[0]) ||
                      (config->backend_type && config->backend_type[0]) ||
                      (config->base_url && config->base_url[0]) ||
                      (config->model && config->model[0]);
    if (configured) {
        image_gen_error_t err_info = {0};
        esp_err_t err = image_gen_runtime_create(config, &replacement, &err_info);
        image_gen_error_clear(&err_info);
        if (err != ESP_OK) {
            return err;
        }
    }

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    image_gen_runtime_handle_t previous = handle->current;
    handle->current = replacement;
    bool retained = (previous != NULL && previous == handle->active);
    xSemaphoreGive(handle->mutex);

    if (!retained) {
        image_gen_runtime_delete(previous);
    }
    return ESP_OK;
}

esp_err_t lua_module_image_gen_register(claw_lua_runtime_handle_t runtime,
                                        const image_gen_config_t *config,
                                        lua_image_gen_handle_t *out_handle)
{
    if (!runtime || !config || !out_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    lua_image_gen_handle_t module = calloc(1, sizeof(*module));
    if (!module) {
        return ESP_ERR_NO_MEM;
    }
    module->mutex = xSemaphoreCreateMutex();
    module->idle_sem = xSemaphoreCreateBinary();
    if (!module->mutex || !module->idle_sem) {
        image_gen_delete(module);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = lua_module_image_gen_configure(module, config);
    if (err == ESP_OK) {
        err = claw_lua_runtime_register_module(runtime, "image_gen", image_gen_open, module, image_gen_delete);
    }
    if (err != ESP_OK) {
        image_gen_delete(module);
    } else {
        *out_handle = module;
    }
    return err;
}
