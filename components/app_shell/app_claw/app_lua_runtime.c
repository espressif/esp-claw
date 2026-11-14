#include "app_lua_runtime.h"
#include <stdlib.h>
#include "claw_paths.h"
#include "sdkconfig.h"
#include "app_lua_modules.h"
#include "claw_lua_module.h"

static claw_lua_runtime_handle_t s_runtime;

claw_lua_runtime_handle_t app_lua_runtime_get(void)
{
    return s_runtime;
}

esp_err_t app_lua_runtime_create(claw_hw_registry_handle_t registry, claw_lua_job_event_cb_t callback, void *ctx)
{
    if (s_runtime)
        return ESP_ERR_INVALID_STATE;
    claw_lua_runtime_config_t *config = calloc(1, sizeof(*config));
    char *results = malloc(CLAW_LUA_JOB_PATH_SIZE);
    if (!config || !results) {
        free(config);
        free(results);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_paths_join(CLAW_PATH_DATA, "lua_results", results, CLAW_LUA_JOB_PATH_SIZE);
    if (err == ESP_OK) {
        config->max_jobs = CONFIG_CLAW_LUA_MAX_JOBS;
        config->max_concurrent = CONFIG_CLAW_LUA_MAX_CONCURRENT;
        config->max_script_bytes = CONFIG_CLAW_LUA_MAX_SCRIPT_BYTES;
        config->max_args_bytes = CONFIG_CLAW_LUA_MAX_ARGS_BYTES;
        config->max_vm_bytes = CONFIG_CLAW_LUA_MAX_VM_BYTES;
        config->max_result_bytes = CONFIG_CLAW_LUA_MAX_RESULT_BYTES;
        config->max_inline_result_bytes = CONFIG_CLAW_LUA_INLINE_RESULT_BYTES;
        config->log_bytes = CONFIG_CLAW_LUA_LOG_BYTES;
        config->result_storage_bytes = CONFIG_CLAW_LUA_RESULT_STORAGE_BYTES;
        config->result_ttl_seconds = CONFIG_CLAW_LUA_RESULT_TTL_SECONDS;
        config->default_timeout_ms = CONFIG_CLAW_LUA_DEFAULT_TIMEOUT_MS;
        config->max_nested_depth = CONFIG_CLAW_LUA_MAX_NESTED_DEPTH;
        config->task_stack_bytes = CONFIG_CLAW_LUA_TASK_STACK_BYTES;
        config->system_root = claw_paths_get(CLAW_PATH_SYSTEM);
        config->data_root = claw_paths_get(CLAW_PATH_DATA);
        config->results_dir = results;
        config->hw_registry = registry;
        config->on_job_event = callback;
        config->user_ctx = ctx;
        err = claw_lua_runtime_create(config, &s_runtime);
    }
    free(results);
    free(config);
    return err;
}

esp_err_t app_lua_runtime_prepare(const app_claw_config_t *config, const app_claw_storage_paths_t *paths)
{
    if (!s_runtime || !config || !paths)
        return ESP_ERR_INVALID_ARG;
    char *path = malloc(CLAW_LUA_JOB_PATH_SIZE);
    if (!path)
        return ESP_ERR_NO_MEM;
    static const char *const builtin[] = {"scripts/builtin", "scripts/builtin/lib"};
    esp_err_t err = ESP_OK;
    for (size_t i = 0; i < sizeof(builtin) / sizeof(builtin[0]) && err == ESP_OK; ++i) {
        err = claw_paths_join(CLAW_PATH_SYSTEM, builtin[i], path, CLAW_LUA_JOB_PATH_SIZE);
        if (err == ESP_OK)
            err = claw_lua_runtime_add_package_path(s_runtime, path);
    }
    free(path);
    if (err == ESP_OK)
        err = app_lua_modules_register(s_runtime, config, paths->fatfs_base_path);
    return err;
}

esp_err_t app_lua_runtime_delete(void)
{
    if (!s_runtime)
        return ESP_OK;
    esp_err_t err = claw_lua_runtime_delete(s_runtime);
    if (err == ESP_OK)
        s_runtime = NULL;
    return err;
}
