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

struct claw_lua_cancel_t {
    atomic_bool requested;
    atomic_uint references;
    claw_lua_cancel_handle_t parent;
};

claw_lua_cancel_handle_t claw_lua_cancel_create(claw_lua_cancel_handle_t parent)
{
    claw_lua_cancel_handle_t cancel = calloc(1, sizeof(*cancel));
    if (!cancel) {
        return NULL;
    }
    atomic_init(&cancel->requested, false);
    atomic_init(&cancel->references, 1);
    cancel->parent = parent;
    if (parent) {
        atomic_fetch_add(&parent->references, 1);
    }
    return cancel;
}

void claw_lua_cancel_release(claw_lua_cancel_handle_t cancel)
{
    if (cancel && atomic_fetch_sub(&cancel->references, 1) == 1) {
        claw_lua_cancel_release(cancel->parent);
        free(cancel);
    }
}

void claw_lua_cancel_request(claw_lua_cancel_handle_t cancel)
{
    atomic_store(&cancel->requested, true);
}

bool claw_lua_cancel_requested(claw_lua_cancel_handle_t cancel)
{
    for (; cancel; cancel = cancel->parent) {
        if (atomic_load(&cancel->requested)) {
            return true;
        }
    }
    return false;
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
    void *next = realloc(pointer, size);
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

bool claw_lua_runtime_stop_requested(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    return call && (claw_lua_cancel_requested(call->cancel) || (call->deadline_us && esp_timer_get_time() >= call->deadline_us));
}

bool claw_lua_runtime_request_stop(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    if (!call) {
        return false;
    }
    claw_lua_cancel_request(call->cancel);
    claw_lua_runtime_wake_cancelled(call->runtime);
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

uint32_t claw_lua_runtime_remaining_ms(lua_State *L, uint32_t operation_ms)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
    if (!call) {
        return operation_ms;
    }
    if (claw_lua_cancel_requested(call->cancel)) {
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

static void vm_hook(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    claw_lua_vm_t *vm = vm_from_state(L);
    if (claw_lua_cancel_requested(vm->call.cancel)) {
        vm->outcome = CLAW_LUA_VM_STOPPED;
        luaL_error(L, "execution cancelled");
    }
    if (vm->call.deadline_us && esp_timer_get_time() >= vm->call.deadline_us) {
        vm->outcome = CLAW_LUA_VM_TIMEOUT;
        luaL_error(L, "execution deadline exceeded");
    }
}

static const char *vm_console_label(const claw_lua_vm_call_t *call)
{
    return call->request->name ? call->request->name : call->request->path ? call->request->path : call->job_id;
}

static int vm_print(lua_State *L)
{
    const claw_lua_vm_call_t *call = claw_lua_vm_call(L);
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
    if (call->log) {
        call->log(call->log_ctx, text, length);
    }
    if (LUA_VM_CONSOLE_OUTPUT) {
        fwrite(text, 1, length, stdout);
        fflush(stdout);
    }
    return 0;
}

static void vm_warn_write(claw_lua_vm_t *vm, const char *text)
{
    size_t length = strlen(text);
    if (vm->call.log) {
        vm->call.log(vm->call.log_ctx, text, length);
    }
    if (LUA_VM_CONSOLE_OUTPUT) {
        fwrite(text, 1, length, stderr);
    }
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
        if (LUA_VM_CONSOLE_OUTPUT) {
            fflush(stderr);
        }
    }
}

static int vm_panic(lua_State *L)
{
    const char *message = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "error object is not a string";
    ESP_LOGE(TAG, "PANIC: unprotected error in call to Lua API (%s)", message);
    return 0;
}

static int vm_denied(lua_State *L)
{
    return luaL_error(L, "use the storage/system modules for host operations");
}

// debug.traceback([message [, level]]) for the running coroutine. The rest of the debug library
// (hooks, locals, upvalues, registry) is withheld because it can bypass the stop hook and module isolation.
static int vm_debug_traceback(lua_State *L)
{
    const char *message = lua_tostring(L, 1);
    if (!message && !lua_isnoneornil(L, 1)) {
        lua_settop(L, 1);
        return 1;
    }
    luaL_traceback(L, L, message, (int)luaL_optinteger(L, 2, 1));
    return 1;
}

static int vm_traceback(lua_State *L)
{
    // Same fallback as the standalone interpreter's message handler.
    const char *message = lua_tostring(L, 1);
    if (!message) {
        if (luaL_callmeta(L, 1, "__tostring") && lua_type(L, -1) == LUA_TSTRING) {
            message = lua_tostring(L, -1);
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
    call->log(call->log_ctx, "[native] ", 9);
    call->log(call->log_ctx, operation, strnlen(operation, LUA_VM_LOG_OPERATION_BYTES));
    call->log(call->log_ctx, ": ", 2);
    call->log(call->log_ctx, message, strnlen(message, LUA_VM_ERROR_BYTES));
    call->log(call->log_ctx, "\n", 1);
}

static void vm_standard_libraries(lua_State *L)
{
    static const luaL_Reg libraries[] = {
        {LUA_GNAME, luaopen_base}, {LUA_LOADLIBNAME, luaopen_package},
        {LUA_COLIBNAME, luaopen_coroutine}, {LUA_TABLIBNAME, luaopen_table},
        {LUA_STRLIBNAME, luaopen_string}, {LUA_MATHLIBNAME, luaopen_math},
        {LUA_UTF8LIBNAME, luaopen_utf8}, {LUA_OSLIBNAME, luaopen_os}, {NULL, NULL},
    };
    for (const luaL_Reg *lib = libraries; lib->name; ++lib) {
        luaL_requiref(L, lib->name, lib->func, 1);
        lua_pop(L, 1);
    }
    // Keep time helpers used by Apps; all host mutations go through modules.
    lua_getglobal(L, "os");
    static const char *const denied[] = {"execute", "exit", "getenv", "remove", "rename", "setlocale", "tmpname"};
    for (size_t i = 0; i < sizeof(denied) / sizeof(denied[0]); ++i) {
        lua_pushnil(L); lua_setfield(L, -2, denied[i]);
    }
    lua_pop(L, 1);
    lua_pushcfunction(L, vm_denied); lua_setglobal(L, "dofile");
    lua_pushcfunction(L, vm_denied); lua_setglobal(L, "loadfile");
    lua_getglobal(L, "package");
    lua_pushnil(L); lua_setfield(L, -2, "loadlib");
    lua_pushliteral(L, ""); lua_setfield(L, -2, "cpath");
    // Only preload and the application's controlled Lua searcher remain.
    lua_getfield(L, -1, "searchers");
    lua_pushnil(L); lua_rawseti(L, -2, 2);
    lua_pushnil(L); lua_rawseti(L, -2, 3);
    lua_pushnil(L); lua_rawseti(L, -2, 4);
    lua_pop(L, 1);
    lua_newtable(L);
    lua_pushcfunction(L, vm_debug_traceback); lua_setfield(L, -2, "traceback");
    lua_pushvalue(L, -1); lua_setglobal(L, LUA_DBLIBNAME);
    // Keep require("debug") on this table instead of searching App files.
    lua_getfield(L, -2, "loaded");
    lua_pushvalue(L, -2); lua_setfield(L, -2, LUA_DBLIBNAME);
    lua_pop(L, 3);
    lua_pushcfunction(L, vm_print); lua_setglobal(L, "print");
}

static int vm_main(lua_State *L)
{
    claw_lua_vm_t *vm = vm_from_state(L);
    vm_standard_libraries(L);
    claw_lua_runtime_load_modules(vm->call.runtime, L);
    if (vm->call.request->args_json) {
        claw_lua_json_decode(L, vm->call.request->args_json, strlen(vm->call.request->args_json));
        luaL_checktype(L, -1, LUA_TTABLE);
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
    snprintf(vm->owner, sizeof(vm->owner), "lua/job/%s", call->job_id);
    if (!vm_read_source(vm)) {
        *error = strdup("cannot read script within configured path/size budget");
        free(vm->source); free(vm);
        return CLAW_LUA_VM_SCRIPT_ERROR;
    }
    lua_State *L = lua_newstate(vm_alloc, call->budget, esp_random());
    if (!L) {
        *error = strdup("VM allocation budget exceeded");
        free(vm->source); free(vm);
        return CLAW_LUA_VM_SCRIPT_ERROR;
    }
    *(claw_lua_vm_t **)lua_getextraspace(L) = vm;
    lua_atpanic(L, vm_panic);
    lua_setwarnf(L, vm_warn, vm);
    void *previous = pthread_getspecific(s_vm_key);
    if (pthread_setspecific(s_vm_key, vm)) {
        lua_close(L); free(vm->source); free(vm);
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
    // Native waits may return cancellation through their own error convention.
    // The host cancellation/deadline is authoritative even if Lua raises first.
    if (claw_lua_cancel_requested(call->cancel)) {
        vm->outcome = CLAW_LUA_VM_STOPPED;
    } else if (call->deadline_us && esp_timer_get_time() >= call->deadline_us) {
        vm->outcome = CLAW_LUA_VM_TIMEOUT;
    }
    lua_sethook(L, NULL, 0, 0);
    vm->cleaning = true;
    if (!claw_lua_runtime_cleanup_modules(call->runtime, L)) {
        vm->outcome = CLAW_LUA_VM_SCRIPT_ERROR;
        free(*error);
        *error = strdup("module cleanup failed");
    }
    lua_close(L);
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
    return claw_lua_runtime_execute_child(call, request, out_json);
}
