/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Single-session browser compatibility; budgets and path policy follow the firmware defaults.
#include "sim_development.h"
#include "claw_lua_internal.h"
#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lauxlib.h"
#include <emscripten.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sim_esp_compat_pump_once(void);

// CONFIG_CLAW_LUA_MAX_VM_BYTES default on PSRAM boards.
#define SIM_MAX_VM_BYTES (4 * 1024 * 1024)
#define SIM_EXIT_MESSAGE "os.exit"
#define SIM_CANCEL_MESSAGE "execution cancelled"
#define SIM_NULL_DEVICE "/dev/null"
#define SIM_TEMP_ROOT "/ramfs"

static const char *const s_system_roots[] = {"/system"};
static const char *const s_data_roots[] = {"/storage", "/apps", "/app", "/uploads", "/tmp", SIM_TEMP_ROOT};

typedef struct sim_module_t {
    char *name;
    void *ctx;
    void (*delete_ctx)(void *);
    struct sim_module_t *next;
} sim_module_t;

typedef struct sim_cleanup_t {
    claw_lua_exit_cleanup_fn_t function;
    struct sim_cleanup_t *next;
} sim_cleanup_t;

// One simulated job: its allocation budget, io file slots, os.exit state and registered modules.
struct claw_lua_runtime_t {
    sim_module_t *modules;
    sim_cleanup_t *cleanups;
    size_t used;
    size_t peak;
    size_t limit;
    size_t open_files;
    FILE *files[CLAW_LUA_MAX_OPEN_FILES];
    FILE *input;
    bool exiting;
    bool cleaning;
    int exit_status;
};

struct claw_lua_buffer_t {
    claw_lua_runtime_handle_t runtime;
    void *data;
    size_t capacity;
};

static void *sim_budget_resize(claw_lua_runtime_handle_t runtime, void *pointer, size_t old_size, size_t size)
{
    if (!size) {
        free(pointer);
        runtime->used -= old_size;
        return NULL;
    }
    if (size > old_size && size - old_size > runtime->limit - runtime->used) {
        return NULL;
    }
    void *next = realloc(pointer, size);
    if (next) {
        runtime->used = runtime->used - old_size + size;
        if (runtime->used > runtime->peak) {
            runtime->peak = runtime->used;
        }
    }
    return next;
}

void sim_runtime_budget_stats(lua_State *L, size_t *total, size_t *used, size_t *peak)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    if (total) {
        *total = runtime ? runtime->limit : 0;
    }
    if (used) {
        *used = runtime ? runtime->used : 0;
    }
    if (peak) {
        *peak = runtime ? runtime->peak : 0;
    }
}

static void *sim_lua_alloc(void *ud, void *pointer, size_t old_size, size_t size)
{
    return sim_budget_resize(ud, pointer, pointer ? old_size : 0, size);
}

claw_lua_runtime_handle_t claw_lua_runtime_from_state(lua_State *L)
{
    void *ud = NULL;
    return lua_getallocf(L, &ud) == sim_lua_alloc ? ud : NULL;
}

lua_State *sim_runtime_open(void)
{
    claw_lua_runtime_handle_t runtime = calloc(1, sizeof(*runtime));
    if (!runtime) {
        return NULL;
    }
    runtime->limit = SIM_MAX_VM_BYTES;
    // The job's standard input is always at end of file.
    runtime->input = fopen(SIM_NULL_DEVICE, "r");
    lua_State *L = runtime->input ? lua_newstate(sim_lua_alloc, runtime, luaL_makeseed(NULL)) : NULL;
    if (!L) {
        if (runtime->input) {
            fclose(runtime->input);
        }
        free(runtime);
        return NULL;
    }
    claw_lua_stdlib_open(L, runtime->input, stdout, stderr);
    return L;
}

static int sim_cleanup_call(lua_State *L)
{
    const sim_cleanup_t *entry = lua_touserdata(L, 1);
    entry->function(L);
    return 0;
}

bool sim_runtime_close(lua_State *L, int *status)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    runtime->cleaning = true;
    for (const sim_cleanup_t *entry = runtime->cleanups; entry; entry = entry->next) {
        lua_pushcfunction(L, sim_cleanup_call);
        lua_pushlightuserdata(L, (void *)entry);
        if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
            printf("Lua module cleanup failed: %s\n", lua_tostring(L, -1));
            lua_pop(L, 1);
        }
    }
    lua_close(L);
    bool exited = runtime->exiting;
    *status = runtime->exit_status;
    for (size_t i = 0; i < CLAW_LUA_MAX_OPEN_FILES; ++i) {
        if (runtime->files[i]) {
            fclose(runtime->files[i]);
            runtime->files[i] = NULL;
        }
    }
    fclose(runtime->input);
    while (runtime->modules) {
        sim_module_t *next = runtime->modules->next;
        if (runtime->modules->delete_ctx) {
            runtime->modules->delete_ctx(runtime->modules->ctx);
        }
        free(runtime->modules->name);
        free(runtime->modules);
        runtime->modules = next;
    }
    while (runtime->cleanups) {
        sim_cleanup_t *next = runtime->cleanups->next;
        free(runtime->cleanups);
        runtime->cleanups = next;
    }
    free(runtime);
    return exited;
}

// The simulator opens modules itself; registration only keeps contexts and cleanups.
esp_err_t claw_lua_runtime_register_module(claw_lua_runtime_handle_t runtime, const char *name,
                                           lua_CFunction open, void *module_ctx, void (*delete_ctx)(void *))
{
    if (!runtime || !name || !name[0] || !open) {
        return ESP_ERR_INVALID_ARG;
    }
    for (const sim_module_t *entry = runtime->modules; entry; entry = entry->next) {
        if (!strcmp(entry->name, name)) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    sim_module_t *entry = calloc(1, sizeof(*entry));
    if (!entry) {
        return ESP_ERR_NO_MEM;
    }
    entry->name = strdup(name);
    if (!entry->name) {
        free(entry);
        return ESP_ERR_NO_MEM;
    }
    entry->ctx = module_ctx;
    entry->delete_ctx = delete_ctx;
    entry->next = runtime->modules;
    runtime->modules = entry;
    return ESP_OK;
}

void *claw_lua_module_context(lua_State *L, const char *name)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    if (!runtime || !name) {
        return NULL;
    }
    for (const sim_module_t *entry = runtime->modules; entry; entry = entry->next) {
        if (!strcmp(entry->name, name)) {
            return entry->ctx;
        }
    }
    return NULL;
}

esp_err_t claw_lua_runtime_register_cleanup(claw_lua_runtime_handle_t runtime, claw_lua_exit_cleanup_fn_t cleanup)
{
    if (!runtime || !cleanup) {
        return ESP_ERR_INVALID_ARG;
    }
    for (const sim_cleanup_t *entry = runtime->cleanups; entry; entry = entry->next) {
        if (entry->function == cleanup) {
            return ESP_OK;
        }
    }
    sim_cleanup_t *entry = calloc(1, sizeof(*entry));
    if (!entry) {
        return ESP_ERR_NO_MEM;
    }
    entry->function = cleanup;
    entry->next = runtime->cleanups;
    runtime->cleanups = entry;
    return ESP_OK;
}

bool sim_runtime_exited(lua_State *L, int *status)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    *status = runtime->exit_status;
    return runtime->exiting;
}

int claw_lua_vm_exit(lua_State *L, int status)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    if (!runtime->exiting) {
        runtime->exiting = true;
        runtime->exit_status = status;
    }
    return luaL_error(L, SIM_EXIT_MESSAGE);
}

bool claw_lua_runtime_stop_requested(lua_State *L)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    return (runtime && runtime->exiting) || EM_ASM_INT({ return Module.__stopRequested ? 1 : 0; }) != 0;
}

void claw_lua_runtime_check_interrupt(lua_State *L)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    if (!runtime || runtime->cleaning) {
        return;
    }
    if (EM_ASM_INT({ return Module.__stopRequested ? 1 : 0; }) != 0) {
        luaL_error(L, SIM_CANCEL_MESSAGE);
    }
    if (runtime->exiting) {
        luaL_error(L, SIM_EXIT_MESSAGE);
    }
}

bool claw_lua_runtime_file_reserve(claw_lua_runtime_handle_t handle)
{
    if (handle->open_files >= CLAW_LUA_MAX_OPEN_FILES) {
        return false;
    }
    ++handle->open_files;
    return true;
}

void claw_lua_runtime_file_release(claw_lua_runtime_handle_t handle)
{
    --handle->open_files;
}

void claw_lua_vm_file_track(lua_State *L, FILE *file)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    for (size_t i = 0; i < CLAW_LUA_MAX_OPEN_FILES; ++i) {
        if (!runtime->files[i]) {
            runtime->files[i] = file;
            return;
        }
    }
}

void claw_lua_vm_file_untrack(lua_State *L, FILE *file)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    for (size_t i = 0; i < CLAW_LUA_MAX_OPEN_FILES; ++i) {
        if (runtime->files[i] == file) {
            runtime->files[i] = NULL;
            return;
        }
    }
}

static bool sim_under(const char *const *roots, size_t count, const char *path)
{
    for (size_t i = 0; i < count; ++i) {
        size_t length = strlen(roots[i]);
        if (!strncmp(roots[i], path, length) && (path[length] == '/' || path[length] == '\0')) {
            return true;
        }
    }
    return false;
}

bool claw_lua_runtime_path_access(lua_State *L, const char *path, bool write, bool recursive)
{
    (void)L; (void)recursive;
    if (!claw_lua_path_canonical(path)) {
        return false;
    }
    bool data = sim_under(s_data_roots, sizeof(s_data_roots) / sizeof(s_data_roots[0]), path);
    return data || (!write && sim_under(s_system_roots, sizeof(s_system_roots) / sizeof(s_system_roots[0]), path));
}

const char *claw_lua_runtime_temp_root(lua_State *L)
{
    (void)L;
    return SIM_TEMP_ROOT;
}

const char *claw_lua_runtime_command_module(lua_State *L)
{
    (void)L;
    return NULL;
}

void claw_lua_buffer_release(claw_lua_buffer_handle_t handle)
{
    if (handle && handle->data) {
        sim_budget_resize(handle->runtime, handle->data, handle->capacity, 0);
        handle->data = NULL;
        handle->capacity = 0;
    }
}

static int sim_buffer_gc(lua_State *L)
{
    claw_lua_buffer_release(lua_touserdata(L, 1));
    return 0;
}

claw_lua_buffer_handle_t claw_lua_buffer_new(lua_State *L)
{
    if (luaL_newmetatable(L, "sim.native_buffer")) {
        lua_pushcfunction(L, sim_buffer_gc); lua_setfield(L, -2, "__gc");
    }
    claw_lua_buffer_handle_t handle = lua_newuserdata(L, sizeof(*handle));
    memset(handle, 0, sizeof(*handle)); lua_pushvalue(L, -2); lua_setmetatable(L, -2); lua_remove(L, -2);
    handle->runtime = claw_lua_runtime_from_state(L);
    return handle;
}

esp_err_t claw_lua_buffer_resize(claw_lua_buffer_handle_t handle, size_t bytes)
{
    if (!handle || !handle->runtime) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bytes) {
        claw_lua_buffer_release(handle);
        return ESP_OK;
    }
    void *data = sim_budget_resize(handle->runtime, handle->data, handle->capacity, bytes);
    if (!data) {
        return ESP_ERR_NO_MEM;
    }
    handle->data = data; handle->capacity = bytes; return ESP_OK;
}

void *claw_lua_buffer_data(claw_lua_buffer_handle_t handle)
{
    return handle->data;
}

size_t claw_lua_buffer_capacity(claw_lua_buffer_handle_t handle)
{
    return handle->capacity;
}

// The browser heap has no system reserve to protect; only the collector pacing applies.
void *claw_lua_alloc_native(lua_State *L, size_t bytes, size_t alignment, uint32_t caps)
{
    if (!L || !bytes) {
        return NULL;
    }
    void *data = heap_caps_aligned_alloc(alignment, bytes, (int)caps);
    if (!data) {
        lua_gc(L, LUA_GCCOLLECT);
        data = heap_caps_aligned_alloc(alignment, bytes, (int)caps);
    }
    if (data) {
        lua_gc(L, LUA_GCSTEP, bytes);
    }
    return data;
}

bool claw_lua_runtime_job_access(lua_State *L, const char *job_id)
{
    return job_id && !strcmp(job_id, claw_lua_runtime_job_id(L));
}

int claw_lua_module_error(lua_State *L, const char *code, const char *message)
{
    lua_pushnil(L); lua_createtable(L, 0, 2);
    lua_pushstring(L, code); lua_setfield(L, -2, "code");
    lua_pushstring(L, message); lua_setfield(L, -2, "message"); return 2;
}

int claw_lua_runtime_require_approval(lua_State *L, const char *api)
{
    (void)api;
    // Native approval-gated device operations are unavailable in this host.
    return claw_lua_module_error(L, "not_supported", "native device approval is unavailable in the simulator");
}

static int sim_traceback(lua_State *L)
{
    luaL_traceback(L, L, lua_tostring(L, 1), 1);
    return 1;
}

int claw_lua_runtime_pcall(lua_State *L, int nargs, int results)
{
    int index = lua_gettop(L) - nargs;
    lua_pushcfunction(L, sim_traceback); lua_insert(L, index);
    int status = lua_pcall(L, nargs, results, index); lua_remove(L, index); return status;
}

void claw_lua_runtime_log(lua_State *L, const char *operation, const char *message)
{
    (void)L;
    fprintf(stderr, "[native] %.64s: %.2048s\n", operation, message);
}

void claw_lua_sleep_ms(lua_State *L, uint32_t ms)
{
    uint32_t elapsed = 0;
    while (elapsed < ms) {
        uint32_t step = ms - elapsed;
        if (step > 20) {
            step = 20;
        }
        claw_lua_runtime_check_interrupt(L);
        sim_esp_compat_pump_once();
        emscripten_sleep(step);
        elapsed += step;
    }
    claw_lua_runtime_check_interrupt(L);
    sim_esp_compat_pump_once();
}

void claw_lua_sleep_until(lua_State *L, int64_t deadline_us)
{
    int64_t now = esp_timer_get_time();
    if (deadline_us <= now) {
        claw_lua_runtime_check_interrupt(L);
        return;
    }
    int64_t remaining_ms = (deadline_us - now + 999) / 1000;
    claw_lua_sleep_ms(L, remaining_ms > UINT32_MAX ? UINT32_MAX : (uint32_t)remaining_ms);
}
