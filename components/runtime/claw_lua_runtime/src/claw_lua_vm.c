/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Protected VM execution, cooperative cancellation and shared nested budgets.
#include "claw_lua_internal.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "lauxlib.h"
#include "lualib.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#define LUA_VM_HOOK_INTERVAL 100
#define LUA_VM_ERROR_BYTES 2048
#define LUA_VM_ERROR_MESSAGE_BYTES 512
#define LUA_VM_LOG_OPERATION_BYTES 64
#define LUA_VM_WARN_PREFIX "Lua warning: "
#define LUA_VM_EXIT_MESSAGE "os.exit"
#define LUA_VM_CANCEL_MESSAGE "execution cancelled"
#define LUA_VM_DEADLINE_MESSAGE "execution deadline exceeded"
#define LUA_VM_OUTPUT_BUFFER_BYTES 512
// Start the next collection cycle as soon as one ends.
#define LUA_VM_GC_PAUSE 100
#ifdef CONFIG_CLAW_LUA_CONSOLE_OUTPUT
#define LUA_VM_CONSOLE_OUTPUT 1
#else
#define LUA_VM_CONSOLE_OUTPUT 0
#endif

static const char *TAG = "lua";

struct claw_lua_budget_t {
    atomic_size_t used;
    atomic_uint references;
    size_t limit;
};

typedef struct {
    claw_lua_vm_call_t call;
    char *source;
    size_t source_length;
    claw_lua_vm_outcome_t outcome;
    char owner[32];
    bool cleaning;
    bool warn_off;
    bool warn_continued;
    bool exiting;
    int exit_status;
    // Job standard streams: stdin is always at end of file, stdout/stderr feed the job log.
    FILE *input;
    FILE *output;
    FILE *error;
    char output_buffer[LUA_VM_OUTPUT_BUFFER_BYTES];
    // Files opened through Lua io; each holds one runtime slot. The global cap bounds a single VM.
    FILE *files[CLAW_LUA_MAX_OPEN_FILES];
    // Circular sentinel head for intrusive exit-cleanup guards (LIFO order).
    claw_lua_guard_t guards_head;
} claw_lua_vm_t;

// TLS holds a borrowed VM frame, restored after a synchronous nested execution.
// Only the process-wide key is global; job state belongs to the runtime.
static pthread_once_t s_vm_key_once = PTHREAD_ONCE_INIT;
static pthread_key_t s_vm_key;
static int s_vm_key_error;

static void vm_key_create(void)
{
    s_vm_key_error = pthread_key_create(&s_vm_key, NULL);
}

claw_lua_budget_handle_t claw_lua_budget_create(size_t limit)
{
    claw_lua_budget_handle_t budget = calloc(1, sizeof(*budget));
    if (!budget) {
        return NULL;
    }
    atomic_init(&budget->used, 0);
    atomic_init(&budget->references, 1);
    budget->limit = limit;
    return budget;
}

void claw_lua_budget_retain(claw_lua_budget_handle_t budget)
{
    atomic_fetch_add(&budget->references, 1);
}

void claw_lua_budget_release(claw_lua_budget_handle_t budget)
{
    if (budget && atomic_fetch_sub(&budget->references, 1) == 1) {
        free(budget);
    }
}

void *claw_lua_budget_resize(claw_lua_budget_handle_t budget, void *pointer, size_t old_size, size_t size)
{
    if (!pointer) {
        old_size = 0;
    }
    if (!size) {
        free(pointer);
        atomic_fetch_sub(&budget->used, old_size);
        return NULL;
    }
    if (size > old_size) {
        size_t increase = size - old_size;
        size_t used = atomic_load(&budget->used);
        do {
            if (used > budget->limit || increase > budget->limit - used) {
                return NULL;
            }
        } while (!atomic_compare_exchange_weak(&budget->used, &used, used + increase));
    }
#if CONFIG_SPIRAM
    // Keep small VM objects off internal RAM, matching the external-stack preference.
    void *next = heap_caps_realloc_prefer(pointer, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
#else
    void *next = realloc(pointer, size);
#endif
    if (!next) {
        if (size > old_size) {
            atomic_fetch_sub(&budget->used, size - old_size);
        }
        return NULL;
    }
    if (old_size > size) {
        atomic_fetch_sub(&budget->used, old_size - size);
    }
    return next;
}

static void *vm_alloc(void *ctx, void *pointer, size_t old_size, size_t size)
{
    return claw_lua_budget_resize(ctx, pointer, old_size, size);
}

static claw_lua_vm_t *vm_from_state(lua_State *L)
{
    return *(claw_lua_vm_t **)lua_getextraspace(L);
}

const claw_lua_vm_call_t *claw_lua_vm_call(lua_State *L)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    return vm ? &vm->call : NULL;
}

claw_lua_runtime_handle_t claw_lua_runtime_from_state(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    return call ? call->runtime : NULL;
}

const claw_execution_context_t *claw_lua_runtime_context(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    return call ? call->context : NULL;
}

#define LUA_APPROVAL_POLL_MS 50
#define LUA_APPROVAL_TIMEOUT_US (INT64_C(60) * 1000000)

static void resume_deadline(claw_lua_vm_t *vm, int64_t elapsed)
{
    if (vm->call.deadline_us) {
        vm->call.deadline_us += elapsed;
        int64_t limit = vm->call.context->deadline_us;
        if (limit && vm->call.deadline_us > limit) {
            vm->call.deadline_us = limit;
        }
    }
}

static const char *approval_wait(lua_State *L, claw_lua_vm_t *vm, const char *api, const char *args)
{
    claw_lua_approval_t *approval = vm->call.approval;
    int64_t started = esp_timer_get_time();
    int64_t deadline = vm->call.deadline_us;
    // Suspend only the script budget. The outer host deadline and cancellation stay live.
    vm->call.deadline_us = vm->call.context->deadline_us;
    esp_err_t result = ESP_ERR_NOT_FINISHED;
    while (!claw_lua_runtime_stop_requested(L) && esp_timer_get_time() - started < LUA_APPROVAL_TIMEOUT_US) {
        result = approval->poll(api, args, approval->ctx);
        if (result != ESP_ERR_NOT_FINISHED ||
                claw_lua_wait_any_try(L, NULL, 0, LUA_APPROVAL_POLL_MS, NULL) == CLAW_LUA_WAIT_STOPPED) {
            break;
        }
    }
    if (result == ESP_ERR_NOT_FINISHED) {
        (void)approval->poll(NULL, NULL, approval->ctx);
    }
    int64_t elapsed = esp_timer_get_time() - started;
    approval->waited_us += elapsed;
    vm->call.deadline_us = deadline;
    resume_deadline(vm, elapsed);
    claw_lua_runtime_check_interrupt(L);
    if (elapsed >= LUA_APPROVAL_TIMEOUT_US) {
        return "approval_timeout";
    }
    return result == ESP_OK ? NULL : "approval_denied";
}

int claw_lua_runtime_require_approval(lua_State *L, const char *api)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    luaL_checktype(L, -1, LUA_TTABLE);
    claw_lua_runtime_check_interrupt(L);
    const claw_execution_context_t *context = vm && !vm->cleaning ? vm->call.context : NULL;
    claw_approval_policy_t policy = context ? context->approval_policy : CLAW_APPROVAL_DENY;
    if (policy == CLAW_APPROVAL_ALLOW) {
        lua_pop(L, 1);
        return 0;
    }
    claw_lua_approval_t *approval = vm ? vm->call.approval : NULL;
    const char *failure = policy == CLAW_APPROVAL_ASK ? "approval_unavailable" : "approval_denied";
    if (policy == CLAW_APPROVAL_ASK && approval && approval->poll && !approval->failure) {
        lua_pushcfunction(L, claw_lua_json_encode);
        lua_insert(L, -2);
        lua_call(L, 1, 1);
        failure = approval_wait(L, vm, api, lua_tostring(L, -1));
    }
    lua_pop(L, 1);
    if (!failure) {
        return 0;
    }
    if (approval && !approval->failure) {
        approval->failure = failure;
    }
    return claw_lua_module_error(L, failure, api);
}

typedef enum {
    VM_INTERRUPT_NONE,
    VM_INTERRUPT_CANCEL,
    VM_INTERRUPT_DEADLINE,
    VM_INTERRUPT_EXIT,
} vm_interrupt_t;

// Host termination takes precedence over a script exit.
static vm_interrupt_t vm_interrupt_reason(const claw_lua_vm_t *vm)
{
    if (!vm) {
        return VM_INTERRUPT_NONE;
    }
    if (claw_lua_scope_cancelled(vm->call.scope)) {
        return VM_INTERRUPT_CANCEL;
    }
    if (vm->call.deadline_us && esp_timer_get_time() >= vm->call.deadline_us) {
        return VM_INTERRUPT_DEADLINE;
    }
    return vm->exiting ? VM_INTERRUPT_EXIT : VM_INTERRUPT_NONE;
}

bool claw_lua_runtime_stop_requested(lua_State *L)
{
    return vm_interrupt_reason(vm_from_state(L)) != VM_INTERRUPT_NONE;
}

void claw_lua_runtime_check_interrupt(lua_State *L)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    if (!vm || vm->cleaning) {
        return;
    }
    switch (vm_interrupt_reason(vm)) {
    case VM_INTERRUPT_CANCEL:
        vm->outcome = CLAW_LUA_VM_STOPPED;
        luaL_error(L, LUA_VM_CANCEL_MESSAGE);
        break;
    case VM_INTERRUPT_DEADLINE:
        vm->outcome = CLAW_LUA_VM_TIMEOUT;
        luaL_error(L, LUA_VM_DEADLINE_MESSAGE);
        break;
    case VM_INTERRUPT_EXIT:
        luaL_error(L, LUA_VM_EXIT_MESSAGE);
        break;
    case VM_INTERRUPT_NONE:
        break;
    }
}

bool claw_lua_runtime_request_stop(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    if (!call) {
        return false;
    }
    claw_lua_scope_cancel(call->scope);
    return true;
}

const char *claw_lua_runtime_job_id(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    return call ? call->job_id : NULL;
}

const char *claw_lua_runtime_script_path(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    return call && call->request ? call->request->path : NULL;
}

size_t claw_lua_runtime_inline_result_limit(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    if (!call) {
        return 0;
    }
    size_t request_limit = call->request ? call->request->max_inline_result_bytes : 0;
    return request_limit ? request_limit : claw_lua_runtime_config(call->runtime)->max_inline_result_bytes;
}

uint32_t claw_lua_runtime_remaining_ms(lua_State *L, uint32_t operation_ms)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    if (!vm) {
        return operation_ms;
    }
    const claw_lua_vm_call_t *call = &vm->call;
    if (vm->exiting || claw_lua_scope_cancelled(call->scope)) {
        return 0;
    }
    if (!call->deadline_us) {
        return operation_ms;
    }
    int64_t remaining = call->deadline_us - esp_timer_get_time();
    if (remaining <= 0) {
        return 0;
    }
    uint64_t milliseconds = ((uint64_t)remaining + 999) / 1000;
    return milliseconds < operation_ms ? (uint32_t)milliseconds : operation_ms;
}

const char *claw_lua_current_owner_tag(void)
{
    if (pthread_once(&s_vm_key_once, vm_key_create) || s_vm_key_error) {
        return NULL;
    }
    claw_lua_vm_t *vm = pthread_getspecific(s_vm_key);
    return vm ? vm->owner : NULL;
}

claw_lua_runtime_handle_t claw_lua_current_runtime(void)
{
    if (pthread_once(&s_vm_key_once, vm_key_create) || s_vm_key_error) {
        return NULL;
    }
    claw_lua_vm_t *vm = pthread_getspecific(s_vm_key);
    return vm ? vm->call.runtime : NULL;
}

bool claw_lua_vm_cleaning(lua_State *L)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    return !vm || vm->cleaning;
}

claw_lua_guard_t *claw_lua_vm_guard_head(lua_State *L)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    return vm ? &vm->guards_head : NULL;
}

static void vm_release_guards(claw_lua_vm_t *vm)
{
    while (vm->guards_head.next != &vm->guards_head) {
        claw_lua_guard_t *guard = vm->guards_head.next;
        void (*release)(claw_lua_guard_t *) = guard->release;
        claw_lua_guard_detach(guard);
        if (release) {
            release(guard);
        }
    }
}

static void vm_hook(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    claw_lua_runtime_check_interrupt(L);
}

int claw_lua_vm_exit(lua_State *L, int status)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    if (!vm->exiting) {
        vm->exiting = true;
        vm->exit_status = status;
    }
    return luaL_error(L, LUA_VM_EXIT_MESSAGE);
}

static const char *vm_console_label(const claw_lua_vm_call_t *call)
{
    return call->request->name ? call->request->name : call->request->path ? call->request->path : call->job_id;
}

static void vm_emit(claw_lua_vm_t *vm, FILE *console, const char *text, size_t length)
{
    if (vm->call.log) {
        vm->call.log(vm->call.log_ctx, text, length, true);
    }
    if (LUA_VM_CONSOLE_OUTPUT) {
        fwrite(text, 1, length, console);
        fflush(console);
    }
}

static ssize_t vm_stdin_read(void *cookie, char *buffer, size_t length)
{
    (void)cookie; (void)buffer; (void)length;
    return 0;
}

static ssize_t vm_stdout_write(void *cookie, const char *text, size_t length)
{
    vm_emit(cookie, stdout, text, length);
    return (ssize_t)length;
}

static ssize_t vm_stderr_write(void *cookie, const char *text, size_t length)
{
    vm_emit(cookie, stderr, text, length);
    return (ssize_t)length;
}

void claw_lua_vm_file_track(lua_State *L, FILE *file)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    for (size_t i = 0; i < CLAW_LUA_MAX_OPEN_FILES; ++i) {
        if (!vm->files[i]) {
            vm->files[i] = file;
            return;
        }
    }
}

void claw_lua_vm_file_untrack(lua_State *L, FILE *file)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    for (size_t i = 0; i < CLAW_LUA_MAX_OPEN_FILES; ++i) {
        if (vm->files[i] == file) {
            vm->files[i] = NULL;
            return;
        }
    }
}

// Files whose finalizer the script replaced are still open after lua_close.
static void vm_close_files(claw_lua_vm_t *vm)
{
    for (size_t i = 0; i < CLAW_LUA_MAX_OPEN_FILES; ++i) {
        if (vm->files[i]) {
            fclose(vm->files[i]);
            vm->files[i] = NULL;
            claw_lua_runtime_file_release(vm->call.runtime);
        }
    }
}

static void vm_close_streams(claw_lua_vm_t *vm)
{
    FILE **streams[] = {&vm->input, &vm->output, &vm->error};
    for (size_t i = 0; i < sizeof(streams) / sizeof(streams[0]); ++i) {
        if (*streams[i]) {
            fclose(*streams[i]);
            *streams[i] = NULL;
        }
    }
}

static const cookie_io_functions_t s_vm_stdin_io = {.read = vm_stdin_read};
static const cookie_io_functions_t s_vm_stdout_io = {.write = vm_stdout_write};
static const cookie_io_functions_t s_vm_stderr_io = {.write = vm_stderr_write};

// Like C stdio: stdout is line buffered, stderr unbuffered.
static bool vm_open_streams(claw_lua_vm_t *vm)
{
    vm->input = fopencookie(vm, "r", s_vm_stdin_io);
    vm->output = fopencookie(vm, "w", s_vm_stdout_io);
    vm->error = fopencookie(vm, "w", s_vm_stderr_io);
    if (vm->input && vm->output && vm->error && !setvbuf(vm->input, NULL, _IONBF, 0) &&
            !setvbuf(vm->output, vm->output_buffer, _IOLBF, sizeof(vm->output_buffer)) && !setvbuf(vm->error, NULL, _IONBF, 0)) {
        return true;
    }
    vm_close_streams(vm);
    return false;
}

static int vm_print(lua_State *L)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    int count = lua_gettop(L);
    // One write per line keeps concurrent jobs from interleaving on the console.
    luaL_Buffer line;
    luaL_buffinit(L, &line);
    for (int i = 1; i <= count; ++i) {
        if (i > 1) {
            luaL_addchar(&line, '\t');
        }
        luaL_tolstring(L, i, NULL);
        luaL_addvalue(&line);
    }
    luaL_addchar(&line, '\n');
    luaL_pushresult(&line);
    size_t length;
    const char *text = lua_tolstring(L, -1, &length);
    // Keep order with buffered io.write output, then emit the line in one piece.
    fflush(vm->output);
    vm_emit(vm, stdout, text, length);
    return 0;
}

static void vm_warn_write(claw_lua_vm_t *vm, const char *text)
{
    fputs(text, vm->error);
}

// Mirrors the lauxlib warning state machine (on by default in Lua 5.5, "@on"/"@off" controls).
static void vm_warn(void *ud, const char *message, int tocont)
{
    claw_lua_vm_t *vm = ud;
    if (!vm->warn_continued) {
        if (!tocont && message[0] == '@') {
            if (!strcmp(message + 1, "off")) {
                vm->warn_off = true;
            } else if (!strcmp(message + 1, "on")) {
                vm->warn_off = false;
            }
            return;
        }
        if (vm->warn_off) {
            return;
        }
        vm_warn_write(vm, LUA_VM_WARN_PREFIX);
    }
    vm_warn_write(vm, message);
    vm->warn_continued = tocont;
    if (!tocont) {
        vm_warn_write(vm, "\n");
    }
}

static int vm_panic(lua_State *L)
{
    const char *message = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "error object is not a string";
    ESP_LOGE(TAG, "PANIC: unprotected error in call to Lua API (%s)", message);
    return 0;
}

static int vm_traceback(lua_State *L)
{
    // Same fallback as the standalone interpreter's message handler.
    const char *message = lua_tostring(L, 1);
    if (!message) {
        if (luaL_callmeta(L, 1, "__tostring") && lua_type(L, -1) == LUA_TSTRING) {
            message = lua_tostring(L, -1);
        } else if (lua_type(L, 1) == LUA_TTABLE && lua_getfield(L, 1, "message") == LUA_TSTRING) {
            // Module calls fail with nil, {code, message}, which assert() raises as the error object.
            message = lua_getfield(L, 1, "code") == LUA_TSTRING ? lua_pushfstring(L, "%s: %s", lua_tostring(L, -1), lua_tostring(L, -2)) : lua_tostring(L, -2);
        } else {
            message = lua_pushfstring(L, "(error object is a %s value)", luaL_typename(L, 1));
        }
    }
    // A long application error must not displace the actual call chain.
    luaL_traceback(L, L, NULL, 1);
    int stack = lua_gettop(L);
    size_t message_length = strlen(message), copied_message = message_length;
    if (copied_message > LUA_VM_ERROR_MESSAGE_BYTES) {
        copied_message = LUA_VM_ERROR_MESSAGE_BYTES;
        while (copied_message && (((unsigned char)message[copied_message] & 0xc0) == 0x80)) {
            --copied_message;
        }
    }
    lua_pushlstring(L, message, copied_message);
    lua_pushliteral(L, "\n");
    lua_pushvalue(L, stack);
    if (copied_message < message_length) {
        lua_pushliteral(L, "\n[traceback truncated]");
        lua_concat(L, 4);
    } else {
        lua_concat(L, 3);
    }
    size_t length;
    const char *trace = lua_tolstring(L, -1, &length);
    if (length > LUA_VM_ERROR_BYTES) {
        size_t copied = LUA_VM_ERROR_BYTES - sizeof("\n[traceback truncated]") + 1;
        while (copied && (((unsigned char)trace[copied] & 0xc0) == 0x80)) {
            --copied;
        }
        lua_pushlstring(L, trace, copied);
        lua_pushliteral(L, "\n[traceback truncated]");
        lua_concat(L, 2);
    }
    return 1;
}

int claw_lua_runtime_pcall(lua_State *L, int nargs, int nresults)
{
    int function = lua_gettop(L) - nargs;
    lua_pushcfunction(L, vm_traceback);
    lua_insert(L, function);
    int status = lua_pcall(L, nargs, nresults, function);
    lua_remove(L, function);
    return status;
}

void claw_lua_runtime_log(lua_State *L, const char *operation, const char *message)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    if (!call || !operation || !message) {
        return;
    }
    // Native diagnostics are per call and can be frequent, so they stay below the default console level.
    ESP_LOGD(TAG, "[%s] [native] %.*s: %.*s", vm_console_label(call), (int)strnlen(operation, LUA_VM_LOG_OPERATION_BYTES), operation,
             (int)strnlen(message, LUA_VM_ERROR_BYTES), message);
    if (!call->log) {
        return;
    }
    call->log(call->log_ctx, "[native] ", 9, false);
    call->log(call->log_ctx, operation, strnlen(operation, LUA_VM_LOG_OPERATION_BYTES), false);
    call->log(call->log_ctx, ": ", 2, false);
    call->log(call->log_ctx, message, strnlen(message, LUA_VM_ERROR_BYTES), false);
    call->log(call->log_ctx, "\n", 1, false);
}

static int vm_main(lua_State *L)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    claw_lua_stdlib_open(L, vm->input, vm->output, vm->error);
    lua_pushcfunction(L, vm_print); lua_setglobal(L, "print");
    claw_lua_runtime_load_modules(vm->call.runtime, L);
    if (vm->call.request->args_json) {
        claw_lua_json_decode(L, vm->call.request->args_json, strlen(vm->call.request->args_json));
        if (!lua_istable(L, -1)) {
            return luaL_error(L, "args must decode to a JSON object/table, got %s", luaL_typename(L, -1));
        }
    } else {
        lua_newtable(L);
    }
    lua_setglobal(L, "args");
    lua_sethook(L, vm_hook, LUA_MASKCOUNT, LUA_VM_HOOK_INTERVAL);
    vm_hook(L, NULL);
    const char *chunk = vm->call.request->path ? lua_pushfstring(L, "@%s", vm->call.request->path) : lua_pushliteral(L, "=lua_exec");
    int status = luaL_loadbufferx(L, vm->source, vm->source_length, chunk, "t");
    lua_remove(L, -2);
    if (status != LUA_OK) {
        return lua_error(L);
    }
    lua_call(L, 0, LUA_MULTRET);
    vm_hook(L, NULL); // pcall inside a script cannot turn a requested stop into success.
    if (vm->call.approval && vm->call.approval->failure) {
        // An ignored denial must never look like a successful tool completion.
        lua_settop(L, 0);
        claw_lua_module_error(L, vm->call.approval->failure, "Operation not authorized. Do not retry automatically.");
    }
    int count = lua_gettop(L);
    int result = 1;
    bool business_error = false;
    if (!count) {
        lua_pushnil(L);
    } else if (count == 2 && lua_isnil(L, 2)) {
        lua_pop(L, 1);
    } else if (count == 2 && lua_isnil(L, 1) && (lua_istable(L, 2) || lua_type(L, 2) == LUA_TSTRING)) {
        business_error = true;
        result = 2;
        if (lua_type(L, 2) == LUA_TSTRING) {
            lua_newtable(L);
            lua_pushliteral(L, "module_error"); lua_setfield(L, -2, "code");
            lua_pushvalue(L, 2); lua_setfield(L, -2, "message");
            result = 3;
        } else {
            lua_pushliteral(L, "code"); lua_rawget(L, 2);
            bool valid_code = lua_type(L, -1) == LUA_TSTRING;
            lua_pop(L, 1);
            lua_pushliteral(L, "message"); lua_rawget(L, 2);
            bool valid_message = lua_type(L, -1) == LUA_TSTRING;
            lua_pop(L, 1);
            if (!valid_code || !valid_message) {
                return luaL_error(L, "invalid_return: error requires code and message strings");
            }
        }
    } else if (count != 1) {
        return luaL_error(L, "invalid_return: pack multiple values into a table");
    }
    vm->outcome = CLAW_LUA_VM_RESULT_ERROR;
    claw_lua_value_error_t err = claw_lua_json_write(L, result, vm->call.write, vm->call.write_ctx);
    if (err) {
        vm->outcome = CLAW_LUA_VM_RESULT_ERROR;
        return luaL_error(L, "script executed; result delivery failed: %s", claw_lua_value_error_name(err));
    }
    vm->outcome = business_error ? CLAW_LUA_VM_BUSINESS_ERROR : CLAW_LUA_VM_OK;
    vm_hook(L, NULL);
    return 0;
}

static bool vm_read_source(claw_lua_vm_t *vm)
{
    const claw_lua_runtime_config_t *config = claw_lua_runtime_config(vm->call.runtime);
    const claw_lua_request_t *request = vm->call.request;
    if (request->code) {
        vm->source_length = strlen(request->code);
        if (vm->source_length > config->max_script_bytes) {
            return false;
        }
        vm->source = strdup(request->code);
        return vm->source != NULL;
    }
    if (!claw_lua_runtime_path_allowed(vm->call.runtime, request->path)) {
        return false;
    }
    FILE *file = fopen(request->path, "rb");
    if (!file) {
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    long length = ftell(file);
    if (length < 0 || (size_t)length > config->max_script_bytes || fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return false;
    }
    vm->source = malloc((size_t)length + 1);
    if (!vm->source) {
        fclose(file);
        return false;
    }
    bool ok = fread(vm->source, 1, (size_t)length, file) == (size_t)length && !ferror(file);
    if (fclose(file)) {
        ok = false;
    }
    vm->source_length = (size_t)length;
    vm->source[length] = '\0';
    return ok;
}

claw_lua_vm_outcome_t claw_lua_vm_execute(const claw_lua_vm_call_t *call, char **error)
{
    *error = NULL;
    if (pthread_once(&s_vm_key_once, vm_key_create) || s_vm_key_error) {
        *error = strdup("cannot initialize VM task context");
        return CLAW_LUA_VM_SCRIPT_ERROR;
    }
    claw_lua_vm_t *vm = calloc(1, sizeof(*vm));
    if (!vm) {
        return CLAW_LUA_VM_SCRIPT_ERROR;
    }
    vm->call = *call;
    vm->guards_head.prev = &vm->guards_head;
    vm->guards_head.next = &vm->guards_head;
    snprintf(vm->owner, sizeof(vm->owner), "lua/job/%s", call->job_id);
    if (!vm_read_source(vm)) {
        *error = strdup("cannot read script within configured path/size budget");
        free(vm->source); free(vm);
        return CLAW_LUA_VM_SCRIPT_ERROR;
    }
    if (!vm_open_streams(vm)) {
        *error = strdup("cannot create standard streams");
        free(vm->source); free(vm);
        return CLAW_LUA_VM_SCRIPT_ERROR;
    }
    lua_State *L = lua_newstate(vm_alloc, call->budget, esp_random());
    if (!L) {
        *error = strdup("VM allocation budget exceeded");
        vm_close_streams(vm); free(vm->source); free(vm);
        return CLAW_LUA_VM_SCRIPT_ERROR;
    }
    *(claw_lua_vm_t **)lua_getextraspace(L) = vm;
    // luaL_Buffer growth fails without Lua's emergency collection, so garbage must not pile up under the budget.
    lua_gc(L, LUA_GCPARAM, LUA_GCPPAUSE, LUA_VM_GC_PAUSE);
    lua_atpanic(L, vm_panic);
    lua_setwarnf(L, vm_warn, vm);
    void *previous = pthread_getspecific(s_vm_key);
    if (pthread_setspecific(s_vm_key, vm)) {
        lua_close(L); vm_close_streams(vm); free(vm->source); free(vm);
        *error = strdup("cannot bind VM task context");
        return CLAW_LUA_VM_SCRIPT_ERROR;
    }
    lua_pushcfunction(L, vm_main);
    int status = claw_lua_runtime_pcall(L, 0, 0);
    if (status != LUA_OK) {
        if (vm->outcome == CLAW_LUA_VM_OK) {
            vm->outcome = CLAW_LUA_VM_SCRIPT_ERROR;
        }
        const char *message = lua_tostring(L, -1);
        *error = strndup(message ? message : "Lua execution failed", LUA_VM_ERROR_BYTES);
    }
    // vm_main checks for an exit before writing a result, so an exit here never follows a delivered result.
    bool exit_settled = vm->exiting;
    char *exit_error = NULL;
    if (vm_interrupt_reason(vm) == VM_INTERRUPT_EXIT) {
        exit_error = *error;
        *error = NULL;
        if (vm->exit_status == EXIT_SUCCESS) {
            lua_settop(L, 0);
            lua_pushnil(L);
            vm->outcome = claw_lua_json_write(L, 1, call->write, call->write_ctx) ? CLAW_LUA_VM_RESULT_ERROR : CLAW_LUA_VM_OK;
            if (vm->outcome != CLAW_LUA_VM_OK) {
                *error = strdup("script exited; result delivery failed");
            }
        } else {
            vm->outcome = CLAW_LUA_VM_SCRIPT_ERROR;
            if (asprintf(error, "script exited with status %d", vm->exit_status) < 0) {
                *error = NULL;
            }
        }
    }
    // Host termination is authoritative even if Lua raised a business error first.
    vm_interrupt_t reason = vm_interrupt_reason(vm);
    if (reason == VM_INTERRUPT_CANCEL) {
        vm->outcome = CLAW_LUA_VM_STOPPED;
    } else if (reason == VM_INTERRUPT_DEADLINE) {
        vm->outcome = CLAW_LUA_VM_TIMEOUT;
    }
    if (vm->outcome == CLAW_LUA_VM_STOPPED || vm->outcome == CLAW_LUA_VM_TIMEOUT) {
        const char *message = vm->outcome == CLAW_LUA_VM_STOPPED ? LUA_VM_CANCEL_MESSAGE : LUA_VM_DEADLINE_MESSAGE;
        const char *traceback = *error ? strstr(*error, "stack traceback:") : NULL;
        if (!traceback && exit_error) {
            traceback = strstr(exit_error, "stack traceback:");
        }
        char *normalized = NULL;
        if (asprintf(&normalized, "%s%s%s", message, traceback ? "\n" : "", traceback ? traceback : "") < 0) {
            normalized = strdup(message);
        }
        free(*error);
        *error = normalized;
    }
    free(exit_error);
    exit_error = NULL;
    lua_sethook(L, NULL, 0, 0);
    vm->cleaning = true;
    vm_release_guards(vm);
    if (!claw_lua_runtime_cleanup_modules(call->runtime, L)) {
        vm->outcome = CLAW_LUA_VM_SCRIPT_ERROR;
        free(*error);
        *error = strdup("module cleanup failed");
    }
    lua_close(L);
    // Neither os.exit(0) nor a finalizer can hide a denied operation.
    if (vm->outcome == CLAW_LUA_VM_OK && call->approval && call->approval->failure) {
        vm->outcome = CLAW_LUA_VM_SCRIPT_ERROR;
        free(*error);
        *error = NULL;
        *error = strdup(call->approval->failure);
    }
    // A finalizer may still call os.exit; a failure status then overrides the delivered result.
    if (!exit_settled && vm->exiting && vm->exit_status != EXIT_SUCCESS &&
            (vm->outcome == CLAW_LUA_VM_OK || vm->outcome == CLAW_LUA_VM_BUSINESS_ERROR)) {
        vm->outcome = CLAW_LUA_VM_SCRIPT_ERROR;
        free(*error);
        if (asprintf(error, "script exited with status %d", vm->exit_status) < 0) {
            *error = NULL;
        }
    }
    vm_close_files(vm);
    // Flushes buffered output into the job log while the log owner is still alive.
    vm_close_streams(vm);
    pthread_setspecific(s_vm_key, previous);
    claw_lua_vm_outcome_t outcome = vm->outcome;
    free(vm->source);
    free(vm);
    return outcome;
}

esp_err_t claw_lua_runtime_run_child(lua_State *parent, const claw_lua_request_t *request, char **out_json)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(parent);
    if (!call || !request || !out_json) {
        return ESP_ERR_INVALID_ARG;
    }
    if (call->depth >= claw_lua_runtime_config(call->runtime)->max_nested_depth) {
        return ESP_ERR_INVALID_SIZE;
    }
    int64_t before = call->approval ? call->approval->waited_us : 0;
    esp_err_t err = claw_lua_runtime_execute_child(call, request, out_json);
    if (call->approval && call->approval->waited_us > before) {
        resume_deadline(vm_from_state(parent), call->approval->waited_us - before);
    }
    return err;
}
