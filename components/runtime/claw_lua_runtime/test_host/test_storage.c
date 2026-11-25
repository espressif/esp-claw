/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include "claw_paths.h"
#include "lua_module_storage.h"
#include "lauxlib.h"
static const char *roots[CLAW_PATH_ROOT_MAX];
const char *claw_paths_get(claw_path_root_t root)
{
    return roots[root];
}

esp_err_t claw_paths_get_space(claw_path_root_t root, uint64_t *total, uint64_t *free_bytes)
{
    (void)root;
    *total = 10000000;
    *free_bytes = 9000000;
    return ESP_OK;
}

static atomic_int rename_call, rename_fail, rename_fail_also, fsync_fail, allocation_fail_size;
int __real_rename(const char *, const char *);
int __wrap_rename(const char *a, const char *b)
{
    int n = atomic_fetch_add(&rename_call, 1) + 1;
    if (n == atomic_load(&rename_fail) || n == atomic_load(&rename_fail_also)) {
        errno = EIO;
        return -1;
    }
    return __real_rename(a, b);
}

int __real_fsync(int);
int __wrap_fsync(int fd)
{
    if (atomic_exchange(&fsync_fail, 0)) {
        errno = ENOSPC;
        return -1;
    }
    return __real_fsync(fd);
}

esp_err_t __real_claw_lua_buffer_resize(claw_lua_buffer_handle_t, size_t);
esp_err_t __wrap_claw_lua_buffer_resize(claw_lua_buffer_handle_t buffer, size_t size)
{
    int expected = (int)size;
    if (expected && atomic_compare_exchange_strong(&allocation_fail_size, &expected, 0)) {
        return ESP_ERR_NO_MEM;
    }
    return __real_claw_lua_buffer_resize(buffer, size);
}

static int fault_arm(lua_State *L)
{
    atomic_store(&rename_call, 0);
    atomic_store(&rename_fail, (int)luaL_optinteger(L, 1, 0));
    atomic_store(&rename_fail_also, (int)luaL_optinteger(L, 2, 0));
    atomic_store(&fsync_fail, lua_toboolean(L, 3));
    atomic_store(&allocation_fail_size, (int)luaL_optinteger(L, 4, 0));
    return 0;
}

static int fault_open(lua_State *L)
{
    lua_pushcfunction(L, fault_arm);
    return 1;
}

static void execute(claw_lua_runtime_handle_t runtime, const char *code, const char *path)
{
    claw_execution_context_t ctx
        = { .source = CLAW_EXECUTION_MODEL, .principal = "storage-test", .session_id = 1 };
    char *owned = NULL;
    if (path) {
        FILE *f = fopen(path, "rb");
        assert(f);
        assert(fseek(f, 0, SEEK_END) == 0);
        long size = ftell(f);
        rewind(f);
        owned = calloc(1, (size_t)size + 1);
        assert(owned && fread(owned, 1, (size_t)size, f) == (size_t)size);
        fclose(f);
        code = owned;
    }
    claw_lua_request_t request = { .code = code };
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, &ctx, id) == ESP_OK);
    free(owned);
    claw_lua_job_snapshot_t result = { 0 };
    assert(claw_lua_runtime_wait(runtime, id, &ctx, 30000, &result) == ESP_OK);
    if (result.status != CLAW_LUA_JOB_DONE) {
        fprintf(stderr, "%s\n", result.json);
    }
    assert(result.status == CLAW_LUA_JOB_DONE);
    claw_lua_runtime_snapshot_free(&result);
}

static void concurrent_edits(claw_lua_runtime_handle_t runtime)
{
    execute(runtime,
            "local s=require('storage');assert(s.write_file(s.get_root_dir()..'/race.txt','original'));return "
            "true",
            NULL);
    const char *code = "local s=require('storage');local root=s.get_root_dir();"
                       "local v=require('json').decode(s.read_file(root..'/oracle.json')).race_version;"
                       "local "
                       "r,e=s.edit_file(root..'/"
                       "race.txt',{expected_version=v,edits={{old_text='original',new_text='winner'}}});"
                       "return r and 'applied' or e.code";
    claw_execution_context_t ctx
        = { .source = CLAW_EXECUTION_MODEL, .principal = "storage-test", .session_id = 1 };
    claw_lua_request_t request = { .code = code };
    claw_lua_job_id_t first, second;
    assert(claw_lua_runtime_submit(runtime, &request, &ctx, first) == ESP_OK);
    assert(claw_lua_runtime_submit(runtime, &request, &ctx, second) == ESP_OK);
    unsigned applied = 0, conflicts = 0;
    for (unsigned i = 0; i < 2; ++i) {
        claw_lua_job_snapshot_t result = { 0 };
        assert(claw_lua_runtime_wait(runtime, i ? second : first, &ctx, 30000, &result) == ESP_OK);
        if (result.status != CLAW_LUA_JOB_DONE) {
            fprintf(stderr, "%s\n", result.json);
        }
        assert(result.status == CLAW_LUA_JOB_DONE);
        applied += strstr(result.json, "applied") != NULL;
        conflicts += strstr(result.json, "version_conflict") != NULL;
        claw_lua_runtime_snapshot_free(&result);
    }
    assert(applied == 1 && conflicts == 1);
}

int main(int argc, char **argv)
{
    assert(argc == 5);
    char *data, *system, *results;
    assert(asprintf(&data, "%s/data", argv[1]) > 0);
    assert(asprintf(&system, "%s/system", argv[1]) > 0);
    assert(asprintf(&results, "%s/results", data) > 0);
    mkdir(data, 0700);
    mkdir(system, 0700);
    roots[CLAW_PATH_DATA] = data;
    roots[CLAW_PATH_SYSTEM] = system;
    claw_lua_runtime_config_t cfg = { .max_jobs = 4,
                                      .max_concurrent = 2,
                                      .max_script_bytes = 65536,
                                      .max_args_bytes = 4096,
                                      .max_vm_bytes = 512 * 1024,
                                      .max_result_bytes = 32768,
                                      .max_inline_result_bytes = 1024,
                                      .log_bytes = 1024,
                                      .result_storage_bytes = 32768,
                                      .result_ttl_seconds = 600,
                                      .default_timeout_ms = 20000,
                                      .max_nested_depth = 4,
                                      .task_stack_bytes = 16384,
                                      .system_root = system,
                                      .data_root = data,
                                      .results_dir = results
                                    };
    for (unsigned restart = 0; restart < 2; ++restart) {
        claw_lua_runtime_handle_t runtime;
        assert(claw_lua_runtime_create(&cfg, &runtime) == ESP_OK);
        assert(lua_module_storage_register(runtime) == ESP_OK);
        assert(claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL) == ESP_OK);
        assert(claw_lua_runtime_register_module(runtime, "storage_test_fault", fault_open, NULL, NULL)
               == ESP_OK);
        assert(claw_lua_runtime_start(runtime) == ESP_OK);
        if (!restart) {
            execute(runtime, NULL, argv[2]);
            concurrent_edits(runtime);
        }
        execute(runtime, NULL, argv[restart ? 4 : 3]);
        assert(claw_lua_runtime_stop(runtime, 30000) == ESP_OK);
        claw_lua_runtime_delete(runtime);
    }
    char *check;
    assert(asprintf(&check, "%s/ambiguous.txt.claw-edit.bak", data) > 0);
    assert(access(check, F_OK) == 0);
    free(check);
    assert(asprintf(&check, "%s/malformed.txt.claw-edit.txn", data) > 0);
    assert(access(check, F_OK) == 0);
    free(check);
    for (unsigned i = 0; i < 3; ++i) {
        const char *names[] = { "orphan", "rollback", "committed" };
        assert(asprintf(&check, "%s/%s.txt.claw-edit.new", data, names[i]) > 0);
        assert(access(check, F_OK) != 0);
        free(check);
        assert(asprintf(&check, "%s/%s.txt.claw-edit.bak", data, names[i]) > 0);
        assert(access(check, F_OK) != 0);
        free(check);
        assert(asprintf(&check, "%s/%s.txt.claw-edit.txn", data, names[i]) > 0);
        assert(access(check, F_OK) != 0);
        free(check);
    }
    free(data);
    free(system);
    free(results);
    puts("storage host tests passed");
    return 0;
}
