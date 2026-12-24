/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Own module registrations, asynchronous jobs and their immutable host context.
#include "claw_lua_internal.h"
#include "claw_lua_result.h"
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "claw_json.h"
#include "claw_task.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"

#define LUA_RUNTIME_POLL_MS 10
#define LUA_RUNTIME_FAILURE_LOG_BYTES 256
#define LUA_RUNTIME_CAPTURE_MARKER_BYTES 48
#define LUA_RUNTIME_TASK_PRIORITY 5
#define LUA_RUNTIME_MAX_SLOTS 64
#define LUA_RUNTIME_TASK_STACK_MIN 8192

static const char *TAG = "lua_runtime";

typedef struct lua_module_entry_t {
    char *name;
    lua_CFunction open;
    void *ctx;
    void (*delete_ctx)(void *);
    struct lua_module_entry_t *next;
} lua_module_entry_t;

typedef struct lua_cleanup_entry_t {
    claw_lua_exit_cleanup_fn_t function;
    struct lua_cleanup_entry_t *next;
} lua_cleanup_entry_t;

typedef struct lua_path_entry_t {
    char *directory;
    struct lua_path_entry_t *next;
} lua_path_entry_t;

typedef struct {
    claw_lua_runtime_handle_t runtime;
    claw_lua_job_id_t id;
    claw_lua_request_t request;
    claw_execution_context_t context;
    claw_lua_job_status_t status;
    claw_lua_vm_outcome_t outcome;
    claw_lua_scope_handle_t scope;
    unsigned depth;
    int64_t finished_us;
    bool active;
    bool router_lane;
    uint64_t seq;
    int64_t created_us;
    int64_t deadline_us;
    char *log;
    size_t log_length;
    size_t log_start;
    uint64_t log_sequence;
    char *capture;  // First half keeps the output head, second half is a ring with its tail
    size_t capture_head_length;
    size_t capture_tail_start;
    size_t capture_tail_length;
    uint64_t capture_total;
    char *value_json;
    char *reference_json;
    char *error;
    claw_lua_budget_handle_t budget;
    claw_lua_ipc_handle_t ipc;
    char *app_id;
    claw_lua_job_id_t app_instance;
    bool background;
} lua_job_t;

struct claw_lua_runtime_t {
    claw_lua_runtime_config_t config;
    SemaphoreHandle_t mutex;
    SemaphoreHandle_t scope_lock;
    bool started;
    bool frozen;
    size_t running;
    size_t router_running;
    size_t background_running;
    uint64_t next_seq;
    lua_module_entry_t *modules;
    lua_cleanup_entry_t *cleanups;
    lua_path_entry_t *paths;
    atomic_size_t open_files;
    lua_job_t **jobs;
    claw_lua_result_store_handle_t results;
    claw_lua_hw_dispatch_handle_t hw_dispatch;
};

const char *claw_lua_job_status_name(claw_lua_job_status_t status)
{
    switch (status) {
    case CLAW_LUA_JOB_QUEUED: return "queued";
    case CLAW_LUA_JOB_RUNNING: return "running";
    case CLAW_LUA_JOB_STOPPING: return "stopping";
    case CLAW_LUA_JOB_DONE: return "done";
    case CLAW_LUA_JOB_FAILED: return "failed";
    case CLAW_LUA_JOB_TIMEOUT: return "timeout";
    case CLAW_LUA_JOB_STOPPED: return "stopped";
    }
    return "invalid";
}

bool claw_lua_job_status_terminal(claw_lua_job_status_t status)
{
    return status == CLAW_LUA_JOB_DONE || status == CLAW_LUA_JOB_FAILED ||
           status == CLAW_LUA_JOB_TIMEOUT || status == CLAW_LUA_JOB_STOPPED;
}

const claw_lua_runtime_config_t *claw_lua_runtime_config(claw_lua_runtime_handle_t handle)
{
    return &handle->config;
}

uint32_t claw_lua_runtime_default_timeout_ms(claw_lua_runtime_handle_t handle)
{
    return handle ? handle->config.default_timeout_ms : 0;
}

static bool runtime_under(const char *root, const char *path)
{
    size_t length = strlen(root);
    return !strncmp(root, path, length) && (path[length] == '/' || path[length] == '\0');
}

static bool runtime_writable(claw_lua_runtime_handle_t handle, const char *path)
{
    return runtime_under(handle->config.data_root, path) ||
           (handle->config.temp_root && runtime_under(handle->config.temp_root, path));
}

bool claw_lua_runtime_path_allowed(claw_lua_runtime_handle_t handle, const char *path)
{
    if (!handle || !path || path[0] != '/' || strstr(path, "..") || strchr(path, '\\')) {
        return false;
    }
    return runtime_under(handle->config.system_root, path) || runtime_writable(handle, path);
}

const char *claw_lua_runtime_temp_root(lua_State *L)
{
    return claw_lua_runtime_from_state(L)->config.temp_root;
}

const char *claw_lua_runtime_command_module(lua_State *L)
{
    return claw_lua_runtime_from_state(L)->config.command_module;
}

static bool runtime_under_casefold(const char *root, const char *path)
{
    size_t length = strlen(root);
    return !strncasecmp(root, path, length) && (path[length] == '/' || path[length] == '\0');
}

bool claw_lua_runtime_path_access(lua_State *L, const char *path, bool write, bool recursive)
{
    claw_lua_runtime_handle_t handle = claw_lua_runtime_from_state(L);
    if (!claw_lua_runtime_path_allowed(handle, path) || !claw_lua_path_canonical(path)) {
        return false;
    }
    if (write && !runtime_writable(handle, path)) {
        return false;
    }
    if (write && recursive && runtime_under_casefold(path, handle->config.results_dir)) {
        return false;
    }
    if (!runtime_under_casefold(handle->config.results_dir, path)) {
        return true;
    }
    return !write && claw_lua_result_path_owned(handle->results, path, claw_lua_runtime_context(L));
}

bool claw_lua_runtime_file_reserve(claw_lua_runtime_handle_t handle)
{
    size_t open = atomic_load(&handle->open_files);
    do {
        if (open >= CLAW_LUA_MAX_OPEN_FILES) {
            return false;
        }
    } while (!atomic_compare_exchange_weak(&handle->open_files, &open, open + 1));
    return true;
}

void claw_lua_runtime_file_release(claw_lua_runtime_handle_t handle)
{
    atomic_fetch_sub(&handle->open_files, 1);
}

static bool runtime_context_valid(const claw_execution_context_t *context)
{
    return context && context->principal && context->principal[0] &&
           context->source >= CLAW_EXECUTION_MODEL && context->source <= CLAW_EXECUTION_MCP;
}

static bool runtime_owned(const lua_job_t *job, const claw_execution_context_t *context)
{
    return (context->source != CLAW_EXECUTION_MODEL && context->source != CLAW_EXECUTION_MCP) ||
           (job->context.session_id == context->session_id && !strcmp(job->context.principal, context->principal));
}

static void runtime_job_free(lua_job_t *job)
{
    if (!job) {
        return;
    }
    free((void *)job->request.code); free((void *)job->request.path);
    free((void *)job->request.args_json); free((void *)job->request.name);
    free((void *)job->request.exclusive);
    free((void *)job->context.principal); free((void *)job->context.tool_call_id);
    free((void *)job->context.channel); free((void *)job->context.chat_id);
    free((void *)job->context.correlation_id);
    free((void *)job->context.event_lane);
    free(job->log); free(job->capture); free(job->value_json); free(job->reference_json); free(job->error);
    claw_lua_ipc_release(job->ipc);
    free(job->app_id);
    claw_lua_budget_release(job->budget);
    claw_lua_scope_release(job->scope);
    free(job);
}

// The error is not script output, so report failures on the console with its first line.
static void runtime_log_failure(const lua_job_t *job, claw_lua_job_status_t status)
{
    if (status != CLAW_LUA_JOB_FAILED && status != CLAW_LUA_JOB_TIMEOUT) {
        return;
    }
    const char *error = job->error ? job->error : job->value_json ? job->value_json : "no error detail";
    size_t length = strcspn(error, "\n");
    char line[LUA_RUNTIME_FAILURE_LOG_BYTES];
    snprintf(line, sizeof(line), "job %s (%s) %s: %.*s", job->id,
             job->request.name ? job->request.name : job->request.path ? job->request.path : "inline",
             status == CLAW_LUA_JOB_TIMEOUT ? "timed out" : "failed", (int)length, error);
    ESP_LOGW(TAG, "%s", line);
}

static bool runtime_copy_string(const char *source, const char **target)
{
    *target = source ? strdup(source) : NULL;
    return !source || *target;
}

static lua_job_t *runtime_job_create(claw_lua_runtime_handle_t handle, const claw_lua_request_t *request,
                                     const claw_execution_context_t *context, const claw_lua_vm_call_t *parent)
{
    lua_job_t *job = calloc(1, sizeof(*job));
    if (!job) {
        return NULL;
    }
    job->runtime = handle;
    job->request.timeout_ms = request->timeout_ms;
    job->request.timeout_set = request->timeout_set;
    job->request.max_inline_result_bytes = request->max_inline_result_bytes;
    job->request.replace = request->replace;
    job->request.on_complete = request->on_complete;
    job->request.completion_ctx = request->completion_ctx;
    // Detached children cannot borrow the parent's interactive session.
    job->context.approval_policy = parent && context->approval_policy == CLAW_APPROVAL_ASK ?
                                   CLAW_APPROVAL_DENY : context->approval_policy;
    job->request.on_approval = job->context.approval_policy == CLAW_APPROVAL_ASK ? request->on_approval : NULL;
    job->request.capture_output = request->capture_output;
    job->context.source = context->source;
    job->context.session_id = context->session_id;
    job->context.agent_id = context->agent_id;
    job->context.turn_id = context->turn_id;
    job->context.request_id = context->request_id;
    job->context.deadline_us = context->deadline_us;
    job->context.event_hops = context->event_hops;
    bool ok =
        runtime_copy_string(request->code, &job->request.code) &&
        runtime_copy_string(request->path, &job->request.path) &&
        runtime_copy_string(request->args_json, &job->request.args_json) &&
        runtime_copy_string(request->name, &job->request.name) &&
        runtime_copy_string(request->exclusive, &job->request.exclusive) &&
        runtime_copy_string(context->principal, &job->context.principal) &&
        runtime_copy_string(context->tool_call_id, &job->context.tool_call_id) &&
        runtime_copy_string(context->channel, &job->context.channel) &&
        runtime_copy_string(context->chat_id, &job->context.chat_id) &&
        runtime_copy_string(context->correlation_id, &job->context.correlation_id) &&
        runtime_copy_string(context->event_lane, &job->context.event_lane);
    if (ok) {
        job->log = malloc(handle->config.log_bytes);
        if (job->request.capture_output) {
            job->capture = malloc(handle->config.log_bytes);
            ok = job->capture != NULL;
        }
    }
    if (ok) {
        if (parent) {
            job->budget = parent->budget;
            claw_lua_budget_retain(job->budget);
        } else {
            job->budget = claw_lua_budget_create(handle->config.max_vm_bytes);
        }
        job->scope = claw_lua_scope_create(handle->scope_lock, parent ? parent->scope : NULL);
        job->depth = parent ? parent->depth + 1 : 0;
    }
    if (!ok || !job->log || !job->budget || !job->scope) {
        runtime_job_free(job);
        return NULL;
    }
    snprintf(job->id, sizeof(job->id), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    job->created_us = esp_timer_get_time();
    uint32_t timeout = request->timeout_set ? request->timeout_ms : handle->config.default_timeout_ms;
    job->deadline_us = timeout ? job->created_us + (int64_t)timeout * 1000 : 0;
    if (context->deadline_us && (!job->deadline_us || context->deadline_us < job->deadline_us)) {
        job->deadline_us = context->deadline_us;
    }
    if (parent && parent->deadline_us && (!job->deadline_us || parent->deadline_us < job->deadline_us)) {
        job->deadline_us = parent->deadline_us;
    }
    return job;
}

static bool runtime_request_valid(claw_lua_runtime_handle_t handle, const claw_lua_request_t *request)
{
    if (!request || (!!request->code == !!request->path)) {
        return false;
    }
    if (request->code && strlen(request->code) > handle->config.max_script_bytes) {
        return false;
    }
    if (request->path && (!claw_lua_runtime_path_allowed(handle, request->path) ||
                          strlen(request->path) >= CLAW_LUA_JOB_PATH_SIZE)) {
        return false;
    }
    if (request->args_json && strlen(request->args_json) > handle->config.max_args_bytes) {
        return false;
    }
    if (request->name && (!request->name[0] || strlen(request->name) >= CLAW_LUA_JOB_NAME_SIZE)) {
        return false;
    }
    if (request->exclusive && (!request->exclusive[0] || strlen(request->exclusive) >= CLAW_LUA_JOB_NAME_SIZE)) {
        return false;
    }
    return request->max_inline_result_bytes <= handle->config.max_inline_result_bytes;
}

// Caller holds the runtime mutex.
static void runtime_capture(lua_job_t *job, const char *text, size_t length)
{
    size_t capacity = job->runtime->config.log_bytes;
    size_t head_capacity = capacity / 2;
    size_t tail_capacity = capacity - head_capacity;
    job->capture_total += length;
    size_t head = head_capacity - job->capture_head_length;
    if (head > length) {
        head = length;
    }
    memcpy(job->capture + job->capture_head_length, text, head);
    job->capture_head_length += head;
    text += head;
    length -= head;
    if (length > tail_capacity) {
        text += length - tail_capacity;
        length = tail_capacity;
    }
    char *tail = job->capture + head_capacity;
    size_t end = (job->capture_tail_start + job->capture_tail_length) % tail_capacity;
    size_t first = tail_capacity - end < length ? tail_capacity - end : length;
    memcpy(tail + end, text, first);
    memcpy(tail, text + first, length - first);
    size_t total = job->capture_tail_length + length;
    if (total > tail_capacity) {
        job->capture_tail_start = (job->capture_tail_start + total - tail_capacity) % tail_capacity;
        job->capture_tail_length = tail_capacity;
    } else {
        job->capture_tail_length = total;
    }
}

static size_t runtime_utf8_sequence(const char *text, size_t length)
{
    unsigned char lead = (unsigned char)text[0];
    size_t size = lead < 0x80 ? 1 : (lead & 0xe0) == 0xc0 ? 2 : (lead & 0xf0) == 0xe0 ? 3 : (lead & 0xf8) == 0xf0 ? 4 : 0;
    return size && size <= length && claw_json_utf8_valid(text, size) ? size : 0;
}

// Returns the captured output as a JSON string literal; a cut between head and tail is marked and
// bytes that are not UTF-8 (binary output or a sequence split by the cut) become '?'.
static char *runtime_capture_json(const lua_job_t *job)
{
    size_t head_capacity = job->runtime->config.log_bytes / 2;
    size_t tail_capacity = job->runtime->config.log_bytes - head_capacity;
    uint64_t omitted = job->capture_total - job->capture_head_length - job->capture_tail_length;
    char marker[LUA_RUNTIME_CAPTURE_MARKER_BYTES] = "";
    if (omitted) {
        snprintf(marker, sizeof(marker), "\n[... %" PRIu64 " bytes omitted ...]\n", omitted);
    }
    size_t marker_length = strlen(marker);
    size_t length = job->capture_head_length + marker_length + job->capture_tail_length;
    char *text = malloc(length + 1);
    if (!text) {
        return NULL;
    }
    memcpy(text, job->capture, job->capture_head_length);
    memcpy(text + job->capture_head_length, marker, marker_length);
    char *tail = text + job->capture_head_length + marker_length;
    for (size_t i = 0; i < job->capture_tail_length; ++i) {
        tail[i] = job->capture[head_capacity + (job->capture_tail_start + i) % tail_capacity];
    }
    size_t out = 0;
    for (size_t in = 0; in < length;) {
        size_t size = runtime_utf8_sequence(text + in, length - in);
        if (!size) {
            text[out++] = '?';
            ++in;
            continue;
        }
        memmove(text + out, text + in, size);
        out += size;
        in += size;
    }
    char *quoted = NULL;
    claw_lua_value_error_t err = claw_lua_json_quote(text, out, &quoted);
    free(text);
    return err == CLAW_LUA_VALUE_OK ? quoted : NULL;
}

static void runtime_log(void *ctx, const char *text, size_t length, bool script_output)
{
    lua_job_t *job = ctx;
    claw_lua_runtime_handle_t handle = job->runtime;
    size_t capacity = handle->config.log_bytes;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (job->capture && script_output) {
        runtime_capture(job, text, length);
    }
    job->log_sequence += length;
    // Only the newest capacity bytes can survive in the ring.
    if (length > capacity) {
        text += length - capacity;
        length = capacity;
    }
    size_t end = (job->log_start + job->log_length) % capacity;
    size_t first = capacity - end < length ? capacity - end : length;
    memcpy(job->log + end, text, first);
    memcpy(job->log, text + first, length - first);
    size_t total = job->log_length + length;
    if (total > capacity) {
        job->log_start = (job->log_start + total - capacity) % capacity;
        job->log_length = capacity;
    } else {
        job->log_length = total;
    }
    xSemaphoreGive(handle->mutex);
}

static void runtime_event(lua_job_t *job)
{
    claw_lua_runtime_handle_t handle = job->runtime;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    claw_lua_job_status_t status = job->status;
    xSemaphoreGive(handle->mutex);
    if (handle->config.on_job_event) {
        handle->config.on_job_event(job->id, status, handle->config.user_ctx);
    }
}

static void runtime_job_task(void *arg)
{
    lua_job_t *job = arg;
    claw_lua_runtime_handle_t handle = job->runtime;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    job->status = claw_lua_scope_cancelled(job->scope) ? CLAW_LUA_JOB_STOPPING : CLAW_LUA_JOB_RUNNING;
    xSemaphoreGive(handle->mutex);
    runtime_event(job);
    claw_lua_result_sink_handle_t sink = NULL;
    size_t inline_limit = job->request.max_inline_result_bytes ?
                          job->request.max_inline_result_bytes : handle->config.max_inline_result_bytes;
    esp_err_t err = claw_lua_result_sink_create(handle->results, inline_limit, &job->context, &sink);
    claw_lua_vm_call_t *call = calloc(1, sizeof(*call));
    if (err == ESP_OK && call) {
        call->runtime = handle; call->request = &job->request; call->context = &job->context;
        call->job_id = job->id; call->scope = job->scope; call->depth = job->depth; call->deadline_us = job->deadline_us;
        call->ipc = job->ipc;
        call->app_id = job->app_id;
        call->app_instance = job->app_instance;
        call->background = job->background;
        claw_lua_approval_t approval = {.poll = job->request.on_approval, .ctx = job->request.completion_ctx};
        call->approval = &approval;
        call->budget = job->budget; call->log = runtime_log; call->log_ctx = job;
        call->write = claw_lua_result_write; call->write_ctx = sink;
        job->outcome = claw_lua_vm_execute(call, &job->error);
        if (job->outcome == CLAW_LUA_VM_OK || job->outcome == CLAW_LUA_VM_BUSINESS_ERROR) {
            err = claw_lua_result_finish(sink, &job->value_json, &job->reference_json);
            if (err != ESP_OK) {
                job->outcome = CLAW_LUA_VM_RESULT_ERROR;
                free(job->error);
                job->error = strdup("script executed; result could not be committed");
            }
        }
    } else {
        job->outcome = CLAW_LUA_VM_SCRIPT_ERROR;
        job->error = strdup("cannot allocate execution resources");
    }
    free(call);
    claw_lua_result_sink_delete(sink);
    claw_lua_ipc_finish(job->ipc);
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    job->finished_us = esp_timer_get_time();
    switch (job->outcome) {
    case CLAW_LUA_VM_OK: job->status = CLAW_LUA_JOB_DONE; break;
    case CLAW_LUA_VM_STOPPED: job->status = CLAW_LUA_JOB_STOPPED; break;
    case CLAW_LUA_VM_TIMEOUT: job->status = CLAW_LUA_JOB_TIMEOUT; break;
    default: job->status = CLAW_LUA_JOB_FAILED; break;
    }
    claw_lua_job_status_t status = job->status;
    xSemaphoreGive(handle->mutex);
    runtime_log_failure(job, status);
    // The record remains pinned until callbacks complete, including reentrant get.
    if (job->request.on_complete) {
        job->request.on_complete(job->id, job->status, job->request.completion_ctx);
        job->request.on_complete = NULL;
        job->request.completion_ctx = NULL;
    }
    runtime_event(job);
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (job->router_lane) {
        --handle->router_running;
    } else {
        --handle->running;
    }
    if (job->background) {
        --handle->background_running;
    }
    job->active = false;
    // A woken parent can submit its next child with the released slot.
    claw_lua_ipc_publish_terminal(job->ipc);
    xSemaphoreGive(handle->mutex);
    claw_task_delete(NULL);
}

static esp_err_t runtime_submit(claw_lua_runtime_handle_t handle, const claw_lua_request_t *request,
                                const claw_execution_context_t *context, claw_lua_job_id_t out_id,
                                const claw_lua_vm_call_t *parent, const claw_lua_ipc_config_t *ipc,
                                claw_lua_ipc_handle_t *endpoint)
{
    if (endpoint) {
        *endpoint = NULL;
    }
    if (!handle || !out_id || !runtime_context_valid(context) || !runtime_request_valid(handle, request)) {
        return ESP_ERR_INVALID_ARG;
    }
    lua_job_t *job = runtime_job_create(handle, request, context, parent);
    if (!job) {
        return ESP_ERR_NO_MEM;
    }
    const char *app_id = parent ? parent->app_id : ipc ? ipc->app_id : NULL;
    job->background = parent ? parent->background : ipc && ipc->background;
    if (app_id) {
        job->app_id = strdup(app_id);
        if (!job->app_id) {
            runtime_job_free(job);
            return ESP_ERR_NO_MEM;
        }
        memcpy(job->app_instance, parent ? parent->app_instance : job->id, sizeof(job->app_instance));
    }
    bool watch = parent && ipc && ipc->watch && endpoint;
    esp_err_t err = claw_lua_ipc_create(job->budget, claw_lua_scope_waker(job->scope), ipc,
                                        watch ? parent->ipc : NULL, &job->ipc);
    if (err != ESP_OK) {
        runtime_job_free(job);
        return err;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (!handle->started) {
        err = ESP_ERR_INVALID_STATE;
        goto rejected;
    }
    size_t slot = handle->config.max_jobs;
    bool found_empty = false;
    uint64_t oldest_seq = UINT64_MAX;
    for (size_t i = 0; i < handle->config.max_jobs; ++i) {
        lua_job_t *other = handle->jobs[i];
        if (!other) {
            slot = i;
            found_empty = true;
            continue;
        }
        if (!strcmp(other->id, job->id)) {
            err = ESP_ERR_INVALID_STATE;
            goto rejected;
        }
        if (!found_empty && !other->active && !claw_lua_ipc_pinned(other->ipc) && other->seq < oldest_seq) {
            slot = i;
            oldest_seq = other->seq;
        }
        if (!other->active || !runtime_owned(other, context)) {
            continue;
        }
        bool same_name = request->name && other->request.name && !strcmp(request->name, other->request.name);
        bool same_exclusive = request->exclusive && other->request.exclusive && !strcmp(request->exclusive, other->request.exclusive);
        if (same_name || same_exclusive) {
            // Replacement cannot overlap hardware ownership: cancel the old job
            // and return busy until its cleanup has actually finished.
            if (request->replace && !claw_lua_job_status_terminal(other->status)) {
                claw_lua_scope_cancel(other->scope);
                other->status = CLAW_LUA_JOB_STOPPING;
            }
            err = CLAW_LUA_ERR_BUSY;
            goto rejected;
        }
    }
    // The router's reserved slot guarantees progress under ordinary load; it
    // must not prevent other router keys from using spare ordinary slots.
    job->router_lane = !parent && !job->app_id && context->source == CLAW_EXECUTION_ROUTER && !handle->router_running;
    if (slot == handle->config.max_jobs ||
            (job->background && handle->background_running + 2 >= handle->config.max_concurrent) ||
            (!job->router_lane && handle->running >= handle->config.max_concurrent)) {
        err = CLAW_LUA_ERR_BUSY; goto rejected;
    }
    runtime_job_free(handle->jobs[slot]);
    job->seq = ++handle->next_seq;
    handle->jobs[slot] = job;
    job->active = true;
    job->status = CLAW_LUA_JOB_QUEUED;
    if (job->router_lane) {
        ++handle->router_running;
    } else {
        ++handle->running;
    }
    if (job->background) {
        ++handle->background_running;
    }
    const claw_task_config_t task_config = {
        .name = "lua_job", .stack_size = handle->config.task_stack_bytes,
        .priority = LUA_RUNTIME_TASK_PRIORITY, .core_id = tskNO_AFFINITY,
        .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM,
    };
    if (claw_task_create(&task_config, runtime_job_task, job, NULL) != pdPASS) {
        if (job->background) {
            --handle->background_running;
        }
        if (job->router_lane) {
            --handle->router_running;
        } else {
            --handle->running;
        }
        handle->jobs[slot] = NULL;
        err = ESP_ERR_NO_MEM;
        goto rejected;
    }
    memcpy(out_id, job->id, sizeof(job->id));
    if (endpoint) {
        claw_lua_ipc_retain(job->ipc);
        *endpoint = job->ipc;
    }
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
rejected:
    xSemaphoreGive(handle->mutex);
    runtime_job_free(job);
    return err;
}

esp_err_t claw_lua_runtime_submit(claw_lua_runtime_handle_t handle, const claw_lua_request_t *request,
                                  const claw_execution_context_t *context, claw_lua_job_id_t out_id)
{
    return runtime_submit(handle, request, context, out_id, NULL, NULL, NULL);
}

esp_err_t claw_lua_ipc_submit(claw_lua_runtime_handle_t handle, const claw_lua_request_t *request,
                              const claw_execution_context_t *context, const claw_lua_ipc_config_t *config,
                              claw_lua_job_id_t id, claw_lua_ipc_handle_t *endpoint)
{
    return runtime_submit(handle, request, context, id, NULL, config, endpoint);
}

esp_err_t claw_lua_runtime_start_child(lua_State *L, const claw_lua_request_t *request, claw_lua_job_id_t out_id)
{
    return claw_lua_ipc_start(L, request, NULL, out_id, NULL);
}

esp_err_t claw_lua_ipc_start(lua_State *L, const claw_lua_request_t *request, const claw_lua_ipc_config_t *config,
                             claw_lua_job_id_t out_id, claw_lua_ipc_handle_t *endpoint)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    if (!call || !request || !out_id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (call->depth >= call->runtime->config.max_nested_depth) {
        return ESP_ERR_INVALID_SIZE;
    }
    return runtime_submit(call->runtime, request, call->context, out_id, call, config, endpoint);
}

esp_err_t claw_lua_ipc_open(lua_State *L, const char *id, claw_lua_ipc_handle_t *out)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    if (!out || !id || !call || !call->ipc) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_lua_runtime_handle_t h = call->runtime;
    xSemaphoreTake(h->mutex, portMAX_DELAY);
    for (size_t i = 0; i < h->config.max_jobs; i++) {
        lua_job_t *job = h->jobs[i];
        if (job && !strcmp(id, job->id) && job->context.source == call->context->source &&
                job->context.session_id == call->context->session_id &&
                !strcmp(job->context.principal, call->context->principal) &&
                !strcmp(job->app_instance, call->app_instance ? call->app_instance : "")) {
            claw_lua_ipc_retain(job->ipc);
            *out = job->ipc;
            break;
        }
    }
    xSemaphoreGive(h->mutex);
    return *out ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static bool runtime_selector_valid(claw_lua_job_selector_t kind, const char *key)
{
    return key && *key && (kind == CLAW_LUA_JOB_BY_ID || kind == CLAW_LUA_JOB_BY_NAME);
}

static lua_job_t *runtime_find_locked(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind,
                                      const char *key, const claw_execution_context_t *context)
{
    lua_job_t *newest = NULL;
    for (size_t i = 0; i < handle->config.max_jobs; ++i) {
        lua_job_t *job = handle->jobs[i];
        if (!job || !runtime_owned(job, context)) {
            continue;
        }
        if (kind == CLAW_LUA_JOB_BY_ID) {
            if (!strcasecmp(job->id, key)) {
                return job;
            }
        } else if (job->request.name && !strcmp(job->request.name, key) &&
                   (!newest || job->seq > newest->seq)) {
            newest = job;
        }
    }
    return newest;
}

esp_err_t claw_lua_runtime_job_state(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                                     const claw_execution_context_t *context, claw_lua_job_state_t *out)
{
    if (!handle || !out || !runtime_selector_valid(kind, key) || !runtime_context_valid(context)) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    lua_job_t *job = runtime_find_locked(handle, kind, key, context);
    if (job) {
        memcpy(out->job_id, job->id, sizeof(out->job_id));
        out->status = job->status;
    }
    xSemaphoreGive(handle->mutex);
    return job ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static cJSON *runtime_job_json(const lua_job_t *job, bool result)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    char sequence[24];
    snprintf(sequence, sizeof(sequence), "%" PRIu64, job->log_sequence);
    bool ok = cJSON_AddStringToObject(root, "job_id", job->id) &&
              cJSON_AddStringToObject(root, "status", claw_lua_job_status_name(job->status)) &&
              cJSON_AddStringToObject(root, "name", job->request.name ? job->request.name : "") &&
              cJSON_AddStringToObject(root, "path", job->request.path ? job->request.path : "") &&
              cJSON_AddStringToObject(root, "correlation_id", job->context.correlation_id ? job->context.correlation_id : "") &&
              cJSON_AddStringToObject(root, "tool_call_id", job->context.tool_call_id ? job->context.tool_call_id : "") &&
              cJSON_AddStringToObject(root, "exclusive", job->request.exclusive ? job->request.exclusive : "") &&
              cJSON_AddNumberToObject(root, "elapsed_ms", ((job->finished_us ? job->finished_us : esp_timer_get_time()) - job->created_us) / 1000) &&
              cJSON_AddStringToObject(root, "log_next_seq", sequence) &&
              cJSON_AddBoolToObject(root, "log_truncated", job->log_sequence > job->log_length);
    if (result && claw_lua_job_status_terminal(job->status)) {
        if (job->capture && job->capture_total) {
            char *output = runtime_capture_json(job);
            ok = ok && output && cJSON_AddRawToObject(root, "output", output);
            free(output);
        }
        if (job->value_json) {
            ok = ok && cJSON_AddRawToObject(root, job->outcome == CLAW_LUA_VM_BUSINESS_ERROR ? "error" : "value", job->value_json);
        }
        if (job->reference_json) {
            ok = ok && cJSON_AddRawToObject(root, "result_ref", job->reference_json);
        }
        if (job->error || (job->status != CLAW_LUA_JOB_DONE && !job->value_json && !job->reference_json)) {
            cJSON *error = cJSON_AddObjectToObject(root, "error");
            ok = ok && error && cJSON_AddStringToObject(error, "code",
                                                        job->outcome == CLAW_LUA_VM_RESULT_ERROR ? "result_delivery_failed" :
                                                        job->outcome == CLAW_LUA_VM_TIMEOUT ? "timeout" :
                                                        job->outcome == CLAW_LUA_VM_STOPPED ? "cancelled" : "execution_failed") &&
                 cJSON_AddStringToObject(error, "message", job->error ? job->error : "execution resources unavailable");
            if (job->error && strstr(job->error, "stack traceback:")) {
                ok = ok && cJSON_AddStringToObject(error, "traceback", job->error) &&
                     cJSON_AddBoolToObject(error, "traceback_truncated", strstr(job->error, "[traceback truncated]") != NULL);
            }
            if (job->request.path) {
                ok = ok && cJSON_AddStringToObject(error, "path", job->request.path);
            }
        }
    }
    if (!ok) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static esp_err_t runtime_snapshot_encode(cJSON *root, claw_lua_job_snapshot_t *out, bool preserve_identity)
{
    if (!root) {
        if (!preserve_identity) {
            memset(out, 0, sizeof(*out));
        } else {
            out->json = NULL;
            out->length = 0;
        }
        return ESP_ERR_NO_MEM;
    }
    out->json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out->json) {
        if (!preserve_identity) {
            memset(out, 0, sizeof(*out));
        } else {
            out->length = 0;
        }
        return ESP_ERR_NO_MEM;
    }
    out->length = strlen(out->json);
    return ESP_OK;
}

esp_err_t claw_lua_runtime_get(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                               const claw_execution_context_t *context, claw_lua_job_snapshot_t *out)
{
    if (!handle || !out || !runtime_selector_valid(kind, key) || !runtime_context_valid(context)) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    lua_job_t *job = runtime_find_locked(handle, kind, key, context);
    cJSON *root = job ? runtime_job_json(job, true) : NULL;
    if (job) {
        memcpy(out->job_id, job->id, sizeof(out->job_id));
        out->status = job->status;
    }
    xSemaphoreGive(handle->mutex);
    if (!job) {
        return ESP_ERR_NOT_FOUND;
    }
    return runtime_snapshot_encode(root, out, false);
}

esp_err_t claw_lua_runtime_wait(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                                const claw_execution_context_t *context, uint32_t wait_ms, claw_lua_job_snapshot_t *out)
{
    if (!handle || !out || !runtime_selector_valid(kind, key) || !runtime_context_valid(context)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!wait_ms) {
        return claw_lua_runtime_get(handle, kind, key, context, out);
    }
    memset(out, 0, sizeof(*out));
    int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    claw_lua_job_id_t resolved_id = {0};
    bool resolved = false;
    cJSON *root = NULL;
    for (;;) {
        xSemaphoreTake(handle->mutex, portMAX_DELAY);
        lua_job_t *job = resolved ? runtime_find_locked(handle, CLAW_LUA_JOB_BY_ID, resolved_id, context)
                         : runtime_find_locked(handle, kind, key, context);
        if (!job) {
            xSemaphoreGive(handle->mutex);
            return ESP_ERR_NOT_FOUND;
        }
        if (!resolved) {
            memcpy(resolved_id, job->id, sizeof(resolved_id));
            resolved = true;
        }
        int64_t left = deadline - esp_timer_get_time();
        if (claw_lua_job_status_terminal(job->status) || left <= 0) {
            memcpy(out->job_id, job->id, sizeof(out->job_id));
            out->status = job->status;
            root = runtime_job_json(job, true);
            xSemaphoreGive(handle->mutex);
            return runtime_snapshot_encode(root, out, false);
        }
        xSemaphoreGive(handle->mutex);
        uint32_t ms = left < LUA_RUNTIME_POLL_MS * 1000 ? (uint32_t)((left + 999) / 1000) : LUA_RUNTIME_POLL_MS;
        TickType_t ticks = pdMS_TO_TICKS(ms);
        vTaskDelay(ticks ? ticks : 1);
    }
}

esp_err_t claw_lua_runtime_list(claw_lua_runtime_handle_t handle, const claw_execution_context_t *context, char **out_json)
{
    if (!handle || !out_json || !runtime_context_valid(context)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_json = NULL;
    cJSON *array = cJSON_CreateArray();
    if (!array) {
        return ESP_ERR_NO_MEM;
    }
    bool ok = true;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    for (size_t i = 0; i < handle->config.max_jobs && ok; ++i) {
        lua_job_t *job = handle->jobs[i];
        if (!job || !runtime_owned(job, context)) {
            continue;
        }
        cJSON *item = runtime_job_json(job, false);
        ok = item && cJSON_AddItemToArray(array, item);
        if (!ok) {
            cJSON_Delete(item);
        }
    }
    xSemaphoreGive(handle->mutex);
    if (ok) {
        *out_json = cJSON_PrintUnformatted(array);
    }
    cJSON_Delete(array);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

static char *runtime_base64(const unsigned char *bytes, size_t length)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t encoded_length = ((length + 2) / 3) * 4;
    char *encoded = malloc(encoded_length + 1);
    if (!encoded) {
        return NULL;
    }
    size_t out = 0;
    for (size_t i = 0; i < length; i += 3) {
        uint32_t word = (uint32_t)bytes[i] << 16;
        if (i + 1 < length) {
            word |= (uint32_t)bytes[i + 1] << 8;
        }
        if (i + 2 < length) {
            word |= bytes[i + 2];
        }
        encoded[out++] = alphabet[(word >> 18) & 63];
        encoded[out++] = alphabet[(word >> 12) & 63];
        encoded[out++] = i + 1 < length ? alphabet[(word >> 6) & 63] : '=';
        encoded[out++] = i + 2 < length ? alphabet[word & 63] : '=';
    }
    encoded[out] = '\0';
    return encoded;
}

esp_err_t claw_lua_runtime_tail(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                                const claw_execution_context_t *context, uint64_t since, size_t max_bytes, char **out_json)
{
    if (!handle || !out_json || !max_bytes || !runtime_selector_valid(kind, key) || !runtime_context_valid(context)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_json = NULL;
    if (max_bytes > handle->config.log_bytes) {
        max_bytes = handle->config.log_bytes;
    }
    char *text = malloc(max_bytes + 1);
    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    claw_lua_job_id_t job_id;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    lua_job_t *job = runtime_find_locked(handle, kind, key, context);
    if (!job) {
        xSemaphoreGive(handle->mutex);
        free(text);
        return ESP_ERR_NOT_FOUND;
    }
    memcpy(job_id, job->id, sizeof(job_id));
    uint64_t start = job->log_sequence - job->log_length;
    bool truncated = since < start;
    if (since < start) {
        since = start;
    }
    if (since > job->log_sequence) {
        since = job->log_sequence;
    }
    size_t length = job->log_sequence - since;
    if (length > max_bytes) {
        length = max_bytes;
    }
    for (size_t i = 0; i < length; ++i) {
        text[i] = job->log[(job->log_start + (size_t)(since - start) + i) % handle->config.log_bytes];
    }
    xSemaphoreGive(handle->mutex);
    text[length] = '\0';
    char *quoted = NULL;
    claw_lua_value_error_t quote_error = claw_lua_json_quote(text, length, &quoted);
    char *base64 = quote_error == CLAW_LUA_VALUE_UTF8 ? runtime_base64((const unsigned char *)text, length) : NULL;
    cJSON *root = cJSON_CreateObject();
    char sequence[24];
    snprintf(sequence, sizeof(sequence), "%" PRIu64, since + length);
    bool ok = root && cJSON_AddStringToObject(root, "job_id", job_id) &&
              ((quoted && cJSON_AddRawToObject(root, "log", quoted)) ||
               (base64 && cJSON_AddStringToObject(root, "log", base64))) &&
              cJSON_AddStringToObject(root, "log_encoding", base64 ? "base64" : "utf-8") &&
              cJSON_AddStringToObject(root, "log_next_seq", sequence) &&
              cJSON_AddBoolToObject(root, "log_truncated", truncated);
    if (ok) {
        *out_json = cJSON_PrintUnformatted(root);
    }
    cJSON_Delete(root);
    free(quoted);
    free(base64);
    free(text);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t claw_lua_runtime_cancel(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                                  const claw_execution_context_t *context, claw_lua_job_snapshot_t *out_snapshot)
{
    if (!handle || !runtime_selector_valid(kind, key) || !runtime_context_valid(context)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (out_snapshot) {
        memset(out_snapshot, 0, sizeof(*out_snapshot));
    }
    cJSON *root = NULL;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    lua_job_t *job = runtime_find_locked(handle, kind, key, context);
    if (job && job->active && !claw_lua_job_status_terminal(job->status)) {
        claw_lua_scope_cancel(job->scope);
        job->status = CLAW_LUA_JOB_STOPPING;
    }
    if (job && out_snapshot) {
        memcpy(out_snapshot->job_id, job->id, sizeof(out_snapshot->job_id));
        out_snapshot->status = job->status;
        root = runtime_job_json(job, true);
    }
    xSemaphoreGive(handle->mutex);
    if (!job) {
        return ESP_ERR_NOT_FOUND;
    }
    return out_snapshot ? runtime_snapshot_encode(root, out_snapshot, true) : ESP_OK;
}

esp_err_t claw_lua_runtime_cancel_all(claw_lua_runtime_handle_t handle, const char *exclusive, const claw_execution_context_t *context)
{
    if (!handle || !runtime_context_valid(context)) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    for (size_t i = 0; i < handle->config.max_jobs; ++i) {
        lua_job_t *job = handle->jobs[i];
        if (!job || !job->active || claw_lua_job_status_terminal(job->status) || !runtime_owned(job, context)) {
            continue;
        }
        if (exclusive && (!job->request.exclusive || strcmp(exclusive, job->request.exclusive))) {
            continue;
        }
        claw_lua_scope_cancel(job->scope);
        job->status = CLAW_LUA_JOB_STOPPING;
    }
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
}

void claw_lua_runtime_snapshot_free(claw_lua_job_snapshot_t *snapshot)
{
    if (!snapshot) {
        return;
    }
    free(snapshot->json);
    memset(snapshot, 0, sizeof(*snapshot));
}

void claw_lua_runtime_buffer_free(void *buffer)
{
    free(buffer);
}

esp_err_t claw_lua_runtime_start(claw_lua_runtime_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    handle->frozen = true;
    handle->started = true;
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
}

esp_err_t claw_lua_runtime_stop(claw_lua_runtime_handle_t handle, uint32_t wait_ms)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    handle->started = false;
    for (size_t i = 0; i < handle->config.max_jobs; ++i) {
        lua_job_t *job = handle->jobs[i];
        if (job && job->active && !claw_lua_job_status_terminal(job->status)) {
            claw_lua_scope_cancel(job->scope);
            job->status = CLAW_LUA_JOB_STOPPING;
        }
    }
    xSemaphoreGive(handle->mutex);
    int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    for (;;) {
        xSemaphoreTake(handle->mutex, portMAX_DELAY);
        bool active = handle->running || handle->router_running;
        xSemaphoreGive(handle->mutex);
        if (!active) {
            return ESP_OK;
        }
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(LUA_RUNTIME_POLL_MS));
    }
}

esp_err_t claw_lua_runtime_create(const claw_lua_runtime_config_t *config, claw_lua_runtime_handle_t *out)
{
    if (!config || !out || !config->system_root || !config->data_root || !config->results_dir ||
            config->system_root[0] != '/' || config->data_root[0] != '/' ||
            strstr(config->system_root, "..") || strstr(config->data_root, "..") || strstr(config->results_dir, "..") ||
            (config->temp_root && (config->temp_root[0] != '/' || strstr(config->temp_root, ".."))) ||
            (config->command_module && !config->command_module[0]) || !config->max_jobs || config->max_jobs > LUA_RUNTIME_MAX_SLOTS || !config->max_concurrent ||
            config->max_concurrent >= config->max_jobs || !config->max_script_bytes || !config->max_args_bytes ||
            !config->max_vm_bytes || !config->max_result_bytes || !config->max_inline_result_bytes ||
            config->max_inline_result_bytes > config->max_result_bytes || !config->log_bytes ||
            !config->result_storage_bytes || !config->result_ttl_seconds ||
            config->task_stack_bytes < LUA_RUNTIME_TASK_STACK_MIN || !config->max_nested_depth ||
            !runtime_under(config->data_root, config->results_dir) ||
            strlen(config->results_dir) <= strlen(config->data_root) + 1) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_lua_runtime_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    handle->config = *config;
    atomic_init(&handle->open_files, 0);
    handle->config.system_root = strdup(config->system_root);
    handle->config.data_root = strdup(config->data_root);
    handle->config.results_dir = strdup(config->results_dir);
    handle->config.temp_root = config->temp_root ? strdup(config->temp_root) : NULL;
    handle->config.command_module = config->command_module ? strdup(config->command_module) : NULL;
    handle->jobs = calloc(config->max_jobs, sizeof(*handle->jobs));
    handle->mutex = xSemaphoreCreateMutex();
    handle->scope_lock = xSemaphoreCreateMutex();
    if (!handle->mutex || !handle->scope_lock || !handle->config.system_root || !handle->config.data_root ||
            !handle->config.results_dir || (config->temp_root && !handle->config.temp_root) ||
            (config->command_module && !handle->config.command_module) || !handle->jobs) {
        if (handle->scope_lock) {
            vSemaphoreDelete(handle->scope_lock);
        }
        if (handle->mutex) {
            vSemaphoreDelete(handle->mutex);
        }
        free((void *)handle->config.system_root); free((void *)handle->config.data_root); free((void *)handle->config.results_dir);
        free((void *)handle->config.temp_root); free((void *)handle->config.command_module);
        free(handle->jobs); free(handle); return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_lua_result_store_create(config, &handle->results);
    if (err != ESP_OK) {
        claw_lua_runtime_delete(handle);
        return err;
    }
    err = claw_lua_hw_dispatch_create(&handle->hw_dispatch);
    if (err != ESP_OK) {
        claw_lua_runtime_delete(handle);
        return err;
    }
    err = claw_lua_runtime_register_module(handle, "wait", claw_lua_wait_open, NULL, NULL);
    if (err != ESP_OK) {
        claw_lua_runtime_delete(handle);
        return err;
    }
    *out = handle;
    return ESP_OK;
}

SemaphoreHandle_t claw_lua_runtime_scope_lock(claw_lua_runtime_handle_t handle)
{
    return handle ? handle->scope_lock : NULL;
}

claw_lua_hw_dispatch_handle_t claw_lua_runtime_hw_dispatch(claw_lua_runtime_handle_t handle)
{
    return handle ? handle->hw_dispatch : NULL;
}

esp_err_t claw_lua_runtime_delete(claw_lua_runtime_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (handle->started || handle->running || handle->router_running) {
        xSemaphoreGive(handle->mutex); return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreGive(handle->mutex);
    for (size_t i = 0; i < handle->config.max_jobs; ++i) {
        runtime_job_free(handle->jobs[i]);
    }
    while (handle->modules) {
        lua_module_entry_t *next = handle->modules->next;
        if (handle->modules->delete_ctx) {
            handle->modules->delete_ctx(handle->modules->ctx);
        }
        free(handle->modules->name); free(handle->modules); handle->modules = next;
    }
    while (handle->cleanups) {
        lua_cleanup_entry_t *next = handle->cleanups->next;
        free(handle->cleanups); handle->cleanups = next;
    }
    while (handle->paths) {
        lua_path_entry_t *next = handle->paths->next;
        free(handle->paths->directory); free(handle->paths); handle->paths = next;
    }
    claw_lua_hw_dispatch_delete(handle->hw_dispatch);
    claw_lua_result_store_delete(handle->results);
    vSemaphoreDelete(handle->scope_lock);
    vSemaphoreDelete(handle->mutex);
    free((void *)handle->config.system_root); free((void *)handle->config.data_root); free((void *)handle->config.results_dir);
    free((void *)handle->config.temp_root); free((void *)handle->config.command_module);
    free(handle->jobs); free(handle);
    return ESP_OK;
}

esp_err_t claw_lua_runtime_register_module(claw_lua_runtime_handle_t handle, const char *name, lua_CFunction open, void *ctx, void (*delete_ctx)(void *))
{
    if (!handle || !name || !name[0] || !open) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->frozen) {
        return ESP_ERR_INVALID_STATE;
    }
    for (lua_module_entry_t *entry = handle->modules; entry; entry = entry->next) {
        if (!strcmp(entry->name, name)) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    lua_module_entry_t *entry = calloc(1, sizeof(*entry));
    if (!entry) {
        return ESP_ERR_NO_MEM;
    }
    entry->name = strdup(name);
    if (!entry->name) {
        free(entry);
        return ESP_ERR_NO_MEM;
    }
    entry->open = open; entry->ctx = ctx; entry->delete_ctx = delete_ctx;
    entry->next = handle->modules; handle->modules = entry;
    return ESP_OK;
}

void *claw_lua_module_context(lua_State *L, const char *name)
{
    claw_lua_runtime_handle_t handle = claw_lua_runtime_from_state(L);
    if (!handle || !name) {
        return NULL;
    }
    for (lua_module_entry_t *entry = handle->modules; entry; entry = entry->next) {
        if (!strcmp(entry->name, name)) {
            return entry->ctx;
        }
    }
    return NULL;
}

esp_err_t claw_lua_runtime_register_cleanup(claw_lua_runtime_handle_t handle, claw_lua_exit_cleanup_fn_t cleanup)
{
    if (!handle || !cleanup) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->frozen) {
        return ESP_ERR_INVALID_STATE;
    }
    for (lua_cleanup_entry_t *entry = handle->cleanups; entry; entry = entry->next) {
        if (entry->function == cleanup) {
            return ESP_OK;
        }
    }
    lua_cleanup_entry_t *entry = calloc(1, sizeof(*entry));
    if (!entry) {
        return ESP_ERR_NO_MEM;
    }
    entry->function = cleanup; entry->next = handle->cleanups; handle->cleanups = entry;
    return ESP_OK;
}

esp_err_t claw_lua_runtime_add_package_path(claw_lua_runtime_handle_t handle, const char *directory)
{
    if (!claw_lua_runtime_path_allowed(handle, directory)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->frozen) {
        return ESP_ERR_INVALID_STATE;
    }
    lua_path_entry_t **cursor = &handle->paths;
    while (*cursor) {
        if (!strcmp((*cursor)->directory, directory)) {
            return ESP_OK;
        }
        cursor = &(*cursor)->next;
    }
    lua_path_entry_t *entry = calloc(1, sizeof(*entry));
    if (!entry) {
        return ESP_ERR_NO_MEM;
    }
    entry->directory = strdup(directory);
    if (!entry->directory) {
        free(entry);
        return ESP_ERR_NO_MEM;
    }
    *cursor = entry;
    return ESP_OK;
}

static void runtime_add_package_templates(luaL_Buffer *path, const char *directory, size_t length)
{
    static const char *const templates[] = {"/" LUA_PATH_MARK ".lua", "/" LUA_PATH_MARK "/init.lua"};
    for (size_t i = 0; i < sizeof(templates) / sizeof(templates[0]); ++i) {
        if (luaL_bufflen(path)) {
            luaL_addstring(path, LUA_PATH_SEP);
        }
        luaL_addlstring(path, directory, length);
        luaL_addstring(path, templates[i]);
    }
}

static int runtime_global_index(lua_State *L)
{
    // Modules are never globals; turn a bare module name into a hint instead of a nil index error.
    const char *name = lua_tostring(L, 2);
    for (int i = 1; name && i <= 2; ++i) {
        if (lua_getfield(L, lua_upvalueindex(i), name) != LUA_TNIL) {
            return luaL_error(L, "global '%s' is nil; modules are not globals, load it with local %s = require('%s')", name, name, name);
        }
        lua_pop(L, 1);
    }
    return 0;
}

void claw_lua_runtime_load_modules(claw_lua_runtime_handle_t handle, lua_State *L)
{
    lua_getglobal(L, "package");
    lua_getfield(L, -1, "preload");
    for (lua_module_entry_t *entry = handle->modules; entry; entry = entry->next) {
        lua_pushcfunction(L, entry->open); lua_setfield(L, -2, entry->name);
    }
    lua_pushglobaltable(L);
    lua_createtable(L, 0, 1);
    lua_pushvalue(L, -3);
    lua_getfield(L, -5, "loaded");
    lua_pushcclosure(L, runtime_global_index, 2); lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    lua_pop(L, 2);
    // Standard package.path: the entry script's directory, then host-registered library directories.
    luaL_Buffer path;
    luaL_buffinit(L, &path);
    const char *script = claw_lua_runtime_script_path(L);
    const char *slash = script ? strrchr(script, '/') : NULL;
    if (slash) {
        runtime_add_package_templates(&path, script, (size_t)(slash - script));
    }
    for (lua_path_entry_t *entry = handle->paths; entry; entry = entry->next) {
        runtime_add_package_templates(&path, entry->directory, strlen(entry->directory));
    }
    luaL_pushresult(&path);
    lua_setfield(L, -2, "path");
    lua_pop(L, 1);
}

static int runtime_cleanup_call(lua_State *L)
{
    lua_cleanup_entry_t *entry = lua_touserdata(L, 1);
    entry->function(L);
    return 0;
}

bool claw_lua_runtime_cleanup_modules(claw_lua_runtime_handle_t handle, lua_State *L)
{
    bool ok = true;
    for (lua_cleanup_entry_t *entry = handle->cleanups; entry; entry = entry->next) {
        lua_pushcfunction(L, runtime_cleanup_call);
        lua_pushlightuserdata(L, entry);
        if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
            lua_pop(L, 1);
            ok = false;
        }
    }
    return ok;
}

esp_err_t claw_lua_runtime_execute_child(const claw_lua_vm_call_t *parent, const claw_lua_request_t *request, char **out_json)
{
    *out_json = NULL;
    claw_lua_runtime_handle_t handle = parent->runtime;
    if (!runtime_request_valid(handle, request)) {
        return ESP_ERR_INVALID_ARG;
    }
    claw_lua_result_sink_handle_t sink = NULL;
    esp_err_t err = claw_lua_result_sink_create(handle->results, handle->config.max_result_bytes, parent->context, &sink);
    if (err != ESP_OK) {
        return err;
    }
    claw_lua_vm_call_t *call = malloc(sizeof(*call));
    if (!call) {
        claw_lua_result_sink_delete(sink);
        return ESP_ERR_NO_MEM;
    }
    *call = *parent;
    call->request = request; call->depth++; call->write = claw_lua_result_write; call->write_ctx = sink;
    if (request->timeout_set && request->timeout_ms) {
        int64_t deadline = esp_timer_get_time() + (int64_t)request->timeout_ms * 1000;
        if (!call->deadline_us || deadline < call->deadline_us) {
            call->deadline_us = deadline;
        }
    }
    char *error = NULL, *value = NULL, *reference = NULL;
    claw_lua_vm_outcome_t outcome = claw_lua_vm_execute(call, &error);
    if (outcome == CLAW_LUA_VM_OK || outcome == CLAW_LUA_VM_BUSINESS_ERROR) {
        err = claw_lua_result_finish(sink, &value, &reference);
    } else {
        err = ESP_FAIL;
    }
    cJSON *root = cJSON_CreateObject();
    bool ok = root && cJSON_AddBoolToObject(root, "ok", outcome == CLAW_LUA_VM_OK && err == ESP_OK);
    if (value) {
        ok = ok && cJSON_AddRawToObject(root, outcome == CLAW_LUA_VM_OK ? "value" : "error", value);
    }
    if (reference) {
        ok = ok && cJSON_AddRawToObject(root, "result_ref", reference);
    }
    if (error || (!value && !reference)) {
        cJSON *detail = cJSON_AddObjectToObject(root, "error");
        ok = ok && detail && cJSON_AddStringToObject(detail, "code",
                                                     outcome == CLAW_LUA_VM_RESULT_ERROR ? "result_delivery_failed" :
                                                     outcome == CLAW_LUA_VM_TIMEOUT ? "timeout" : outcome == CLAW_LUA_VM_STOPPED ? "cancelled" : "execution_failed") &&
             cJSON_AddStringToObject(detail, "message", error ? error : "child result delivery failed");
        if (error && strstr(error, "stack traceback:")) {
            ok = ok && cJSON_AddStringToObject(detail, "traceback", error) &&
                 cJSON_AddBoolToObject(detail, "traceback_truncated", strstr(error, "[traceback truncated]") != NULL);
        }
    }
    if (ok) {
        *out_json = cJSON_PrintUnformatted(root);
    }
    cJSON_Delete(root);
    free(error); free(value); free(reference); free(call);
    claw_lua_result_sink_delete(sink);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

#define LUA_MODULE_INDEX_MAX 256
#define LUA_MODULE_INDEX_DEPTH 8
#define LUA_MODULE_INDEX_DIR_MT "claw.module_index_dir"
#define LUA_BUILTIN_LIB_DIR "scripts/builtin/lib/"
#define LUA_BUILTIN_SKILL_DIR "skills/builtin_lua_modules/"

static int runtime_index_close(lua_State *L)
{
    DIR **directory = lua_touserdata(L, 1);
    if (*directory) {
        closedir(*directory);
        *directory = NULL;
    }
    return 0;
}

static void runtime_index_add(lua_State *L, int index, int seen, const char *name, const char *path)
{
    lua_getfield(L, seen, name);
    bool exists = !lua_isnil(L, -1); lua_pop(L, 1);
    if (exists) {
        return;
    }
    lua_Integer count = (lua_Integer)lua_rawlen(L, index);
    if (count >= LUA_MODULE_INDEX_MAX) {
        luaL_error(L, "module index exceeds configured discovery limit");
    }
    lua_pushboolean(L, true); lua_setfield(L, seen, name);
    lua_createtable(L, 0, 4);
    lua_pushstring(L, name); lua_setfield(L, -2, "name");
    lua_pushstring(L, path ? "lua" : "native"); lua_setfield(L, -2, "kind");
    if (path) {
        lua_pushstring(L, path);
        lua_setfield(L, -2, "path");
    }
    int item = lua_gettop(L);
    const char *root = claw_lua_runtime_config(claw_lua_runtime_from_state(L))->system_root;
    if (path) {
        size_t root_length = strlen(root), lib_length = strlen(LUA_BUILTIN_LIB_DIR);
        bool builtin = !strncmp(path, root, root_length) && path[root_length] == '/' &&
                       !strncmp(path + root_length + 1, LUA_BUILTIN_LIB_DIR, lib_length);
        // Built-in library docs ship in the builtin_lua_modules skill; other libraries keep theirs beside the source.
        const char *stem = builtin ? path + root_length + 1 + lib_length : path;
        lua_pushlstring(L, stem, strlen(stem) - 4);
        if (builtin) {
            lua_pushfstring(L, "%s/" LUA_BUILTIN_SKILL_DIR LUA_BUILTIN_LIB_DIR "%s.md", root, lua_tostring(L, -1));
        } else {
            lua_pushfstring(L, "%s.md", lua_tostring(L, -1));
        }
        lua_remove(L, -2);
        if (!access(lua_tostring(L, -1), R_OK)) {
            lua_setfield(L, item, "documentation");
        } else {
            lua_pop(L, 1);
        }
        lua_rawseti(L, index, count + 1);
        return;
    }
    const char *prefixes[] = {"lua_module_", "lua_driver_"};
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i) {
        lua_pushfstring(L, "%s/" LUA_BUILTIN_SKILL_DIR "scripts/docs/%s%s.md", root, prefixes[i], name);
        if (!access(lua_tostring(L, -1), R_OK)) {
            lua_setfield(L, item, "documentation");
            break;
        }
        lua_pop(L, 1);
    }
    lua_rawseti(L, index, count + 1);
}

static void runtime_index_directory(lua_State *L, int index, int seen, const char *directory, const char *prefix, unsigned depth)
{
    if (depth > LUA_MODULE_INDEX_DEPTH) {
        luaL_error(L, "module index exceeds directory depth limit");
    }
    DIR **guard = lua_newuserdatauv(L, sizeof(*guard), 0);
    *guard = NULL;
    luaL_getmetatable(L, LUA_MODULE_INDEX_DIR_MT); lua_setmetatable(L, -2);
    *guard = opendir(directory);
    if (!*guard) {
        lua_pop(L, 1);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(*guard))) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        const char *path = lua_pushfstring(L, "%s/%s", directory, entry->d_name);
        const char *name = lua_pushfstring(L, "%s%s", prefix, entry->d_name);
        struct stat st;
        if (!stat(path, &st)) {
            if (S_ISDIR(st.st_mode) && !strchr(entry->d_name, '.')) {
                const char *child_prefix = lua_pushfstring(L, "%s.", name);
                runtime_index_directory(L, index, seen, path, child_prefix, depth + 1);
                lua_pop(L, 1);
            } else {
                size_t length = strlen(name);
                if (S_ISREG(st.st_mode) && length > 4 && !strcmp(name + length - 4, ".lua") &&
                        strcspn(entry->d_name, ".") == strlen(entry->d_name) - 4) {
                    const char *module = lua_pushlstring(L, name, length - 4);
                    runtime_index_add(L, index, seen, module, path);
                    lua_pop(L, 1);
                }
            }
        }
        lua_pop(L, 2);
    }
    closedir(*guard); *guard = NULL;
    lua_pop(L, 1);
}

int claw_lua_runtime_push_modules(lua_State *L)
{
    claw_lua_runtime_handle_t handle = claw_lua_runtime_from_state(L);
    if (!handle) {
        return luaL_error(L, "module discovery requires a managed VM");
    }
    if (luaL_newmetatable(L, LUA_MODULE_INDEX_DIR_MT)) {
        lua_pushcfunction(L, runtime_index_close); lua_setfield(L, -2, "__gc");
    }
    lua_pop(L, 1);
    lua_newtable(L); int seen = lua_gettop(L);
    claw_lua_json_new_array(L); int index = lua_gettop(L);
    for (lua_module_entry_t *entry = handle->modules; entry; entry = entry->next) {
        runtime_index_add(L, index, seen, entry->name, NULL);
    }
    for (lua_path_entry_t *entry = handle->paths; entry; entry = entry->next) {
        runtime_index_directory(L, index, seen, entry->directory, "", 0);
    }
    return 1;
}
