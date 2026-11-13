// Temporary registry adapter during migration. All execution belongs to the
// application-owned claw_lua_runtime; removed with the capability registry.
#include "cap_lua.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "claw_cap.h"
#include "cJSON.h"
#include "esp_timer.h"

static claw_lua_runtime_handle_t s_runtime; // Borrowed, no VM/job ownership here.
static const claw_execution_context_t s_service = {.source = CLAW_EXECUTION_SERVICE, .principal = "legacy-host"};

esp_err_t cap_lua_bind_runtime(claw_lua_runtime_handle_t runtime)
{
    if (!runtime || s_runtime) return ESP_ERR_INVALID_STATE;
    s_runtime = runtime;
    return ESP_OK;
}

static esp_err_t cap_lua_group_start(void) { return claw_lua_runtime_start(s_runtime); }

static esp_err_t copy_result(char *owned, char *output, size_t size)
{
    if (!owned) return ESP_ERR_NO_MEM;
    esp_err_t err = ESP_OK;
    if (!output || !size) err = ESP_ERR_INVALID_ARG;
    else if (strlen(owned) >= size) {
        snprintf(output, size, "{\"error\":{\"code\":\"legacy_output_limit\",\"message\":\"Read the retained Lua job result through thread.get; do not repeat the script\"}}");
        err = ESP_ERR_INVALID_SIZE;
    } else memcpy(output, owned, strlen(owned) + 1);
    free(owned);
    return err;
}

static const char *text_field(const cJSON *root, const char *field)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, field));
}

static claw_execution_context_t adapter_context(const claw_cap_call_context_t *ctx)
{
    claw_execution_context_t result = s_service;
    if (ctx) {
        result.channel = ctx->channel; result.chat_id = ctx->chat_id;
        result.correlation_id = ctx->correlation_id; result.request_id = ctx->request_id;
        if (ctx->caller == CLAW_CAP_CALLER_AGENT || ctx->caller == CLAW_CAP_CALLER_SUB_AGENT) {
            result.source = CLAW_EXECUTION_MODEL;
            result.principal = ctx->session_id ? ctx->session_id : "legacy-agent";
            result.session_id = ctx->session_id ? strtoull(ctx->session_id, NULL, 10) : 0;
        }
    }
    return result;
}

static esp_err_t run_request(const claw_lua_request_t *request, const claw_execution_context_t *ctx,
                             uint32_t wait_ms, char *output, size_t size)
{
    claw_lua_job_id_t id;
    esp_err_t err = claw_lua_runtime_submit(s_runtime, request, ctx, id);
    if (err != ESP_OK) return err;
    claw_lua_job_snapshot_t snapshot;
    err = claw_lua_runtime_wait(s_runtime, id, ctx, wait_ms, &snapshot);
    return err == ESP_OK ? copy_result(snapshot.json, output, size) : err;
}

static esp_err_t run_json(const char *input, const claw_cap_call_context_t *context, bool detached, char *output, size_t size)
{
    cJSON *root = cJSON_Parse(input);
    if (!cJSON_IsObject(root)) { cJSON_Delete(root); return ESP_ERR_INVALID_ARG; }
    const cJSON *timeout = cJSON_GetObjectItemCaseSensitive(root, "timeout_ms");
    if (timeout && (!cJSON_IsNumber(timeout) || timeout->valuedouble < 0 || timeout->valuedouble > UINT32_MAX)) {
        cJSON_Delete(root); return ESP_ERR_INVALID_ARG;
    }
    const cJSON *args = cJSON_GetObjectItemCaseSensitive(root, "args");
    char *args_json = args ? cJSON_PrintUnformatted(args) : NULL;
    claw_lua_request_t request = {
        .path = text_field(root, "path"), .args_json = args_json,
        .name = text_field(root, "name"), .exclusive = text_field(root, "exclusive"),
        .replace = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "replace")),
        .timeout_set = timeout != NULL, .timeout_ms = timeout ? (uint32_t)timeout->valuedouble : 0,
        // The old registry passes a fixed buffer; persist larger values in the new store.
        .max_inline_result_bytes = 1024,
    };
    claw_execution_context_t ctx = adapter_context(context);
    esp_err_t err = args && !args_json ? ESP_ERR_NO_MEM : run_request(&request, &ctx, detached ? 0 : 1000, output, size);
    free(args_json); cJSON_Delete(root);
    return err;
}

static esp_err_t cap_lua_run_script_execute(const char *input, const claw_cap_call_context_t *context, char *output, size_t size)
{ return run_json(input, context, false, output, size); }
static esp_err_t cap_lua_run_script_async_execute(const char *input, const claw_cap_call_context_t *context, char *output, size_t size)
{ return run_json(input, context, true, output, size); }

static esp_err_t job_action(const char *input, const claw_cap_call_context_t *context, char *output, size_t size, const char *action)
{
    cJSON *root = cJSON_Parse(input ? input : "{}");
    if (!cJSON_IsObject(root)) { cJSON_Delete(root); return ESP_ERR_INVALID_ARG; }
    const char *selector = text_field(root, "job_id");
    if (!selector) selector = text_field(root, "name");
    claw_execution_context_t ctx = adapter_context(context);
    esp_err_t err = ESP_OK;
    char *json = NULL;
    if (!strcmp(action, "list")) err = claw_lua_runtime_list(s_runtime, &ctx, &json);
    else if (!strcmp(action, "stop_all")) {
        err = claw_lua_runtime_cancel_all(s_runtime, text_field(root, "exclusive"), &ctx);
        if (err == ESP_OK) err = claw_lua_runtime_list(s_runtime, &ctx, &json);
    } else if (!selector) err = ESP_ERR_INVALID_ARG;
    else if (!strcmp(action, "tail")) {
        const cJSON *seq = cJSON_GetObjectItemCaseSensitive(root, "since_seq");
        const cJSON *limit = cJSON_GetObjectItemCaseSensitive(root, "max_bytes");
        err = claw_lua_runtime_tail(s_runtime, selector, &ctx,
            cJSON_IsNumber(seq) && seq->valuedouble >= 0 ? (uint64_t)seq->valuedouble : 0,
            cJSON_IsNumber(limit) && limit->valuedouble > 0 ? (size_t)limit->valuedouble : 1024, &json);
    } else {
        if (!strcmp(action, "stop")) err = claw_lua_runtime_cancel(s_runtime, selector, &ctx);
        claw_lua_job_snapshot_t snapshot;
        if (err == ESP_OK) {
            err = claw_lua_runtime_get(s_runtime, selector, &ctx, &snapshot);
            if (err == ESP_OK) json = snapshot.json;
        }
    }
    cJSON_Delete(root);
    return err == ESP_OK ? copy_result(json, output, size) : err;
}
#define ADAPTER_JOB(name, action) \
    static esp_err_t name(const char *input, const claw_cap_call_context_t *context, char *output, size_t size) \
    { return job_action(input, context, output, size, action); }
ADAPTER_JOB(cap_lua_list_async_jobs_execute, "list")
ADAPTER_JOB(cap_lua_get_async_job_execute, "get")
ADAPTER_JOB(cap_lua_tail_async_job_execute, "tail")
ADAPTER_JOB(cap_lua_stop_async_job_execute, "stop")
ADAPTER_JOB(cap_lua_stop_all_async_jobs_execute, "stop_all")

esp_err_t cap_lua_run_script(const char *path, const char *args, uint32_t timeout, char *output, size_t size)
{
    claw_lua_request_t request = {.path = path, .args_json = args, .timeout_ms = timeout, .timeout_set = timeout != 0, .max_inline_result_bytes = 1024};
    return run_request(&request, &s_service, 1000, output, size);
}
esp_err_t cap_lua_run_script_async(const char *path, const char *args, uint32_t timeout, const char *name,
                                  const char *exclusive, bool replace, char *output, size_t size)
{
    claw_lua_request_t request = {.path = path, .args_json = args, .timeout_ms = timeout, .timeout_set = true,
        .name = name, .exclusive = exclusive, .replace = replace, .max_inline_result_bytes = 1024};
    return run_request(&request, &s_service, 0, output, size);
}
esp_err_t cap_lua_list_jobs(const char *status, char *output, size_t size)
{
    (void)status;
    char *json = NULL;
    esp_err_t err = claw_lua_runtime_list(s_runtime, &s_service, &json);
    return err == ESP_OK ? copy_result(json, output, size) : err;
}
esp_err_t cap_lua_get_job(const char *selector, char *output, size_t size)
{
    claw_lua_job_snapshot_t snapshot;
    esp_err_t err = claw_lua_runtime_get(s_runtime, selector, &s_service, &snapshot);
    return err == ESP_OK ? copy_result(snapshot.json, output, size) : err;
}
esp_err_t cap_lua_stop_job(const char *selector, uint32_t wait_ms, char *output, size_t size)
{
    esp_err_t err = claw_lua_runtime_cancel(s_runtime, selector, &s_service);
    claw_lua_job_snapshot_t snapshot;
    if (err == ESP_OK) err = claw_lua_runtime_wait(s_runtime, selector, &s_service, wait_ms, &snapshot);
    return err == ESP_OK ? copy_result(snapshot.json, output, size) : err;
}
esp_err_t cap_lua_stop_all_jobs(const char *exclusive, uint32_t wait_ms, char *output, size_t size)
{
    (void)wait_ms;
    esp_err_t err = claw_lua_runtime_cancel_all(s_runtime, exclusive, &s_service);
    return err == ESP_OK ? cap_lua_list_jobs(NULL, output, size) : err;
}
static const claw_cap_descriptor_t s_lua_descriptors[] = {
    {
        .id = "lua_run_script",
        .name = "lua_run_script",
        .family = "automation",
        .description = "Run a Lua script synchronously with optional args and timeout.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
        "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
        "\"args\":{\"type\":\"object\","
        "\"description\":\"Lua script arguments object keyed by parameter name.\","
        "\"additionalProperties\":true},"
        "\"timeout_ms\":{\"type\":\"integer\"}},\"required\":[\"path\"]}",
        .execute = cap_lua_run_script_execute,
    },
    {
        .id = "lua_run_script_async",
        .name = "lua_run_script_async",
        .family = "automation",
        .description =
        "Run Lua async; returns job id. timeout_ms=0 runs until cancelled. "
        "Use name/exclusive for conflicts; replace=true takes over. Read running, "
        "final, or failed-job logs with lua_get_async_job or lua_tail_async_job "
        "using returned job id.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
        "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
        "\"args\":{\"type\":\"object\","
        "\"description\":\"Lua script arguments object keyed by parameter name.\","
        "\"additionalProperties\":true},"
        "\"timeout_ms\":{\"type\":\"integer\",\"minimum\":0},\"log_bytes\":{\"type\":\"integer\","
        "\"minimum\":1024,\"maximum\":16384},\"name\":{\"type\":\"string\"},"
        "\"exclusive\":{\"type\":\"string\"},"
        "\"replace\":{\"type\":\"boolean\"}},\"required\":[\"path\"]}",
        .execute = cap_lua_run_script_async_execute,
    },
    {
        .id = "lua_list_async_jobs",
        .name = "lua_list_async_jobs",
        .family = "automation",
        .description = "List Lua async jobs by optional status filter.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
        "{\"type\":\"object\",\"properties\":{\"status\":{\"type\":\"string\",\"enum\":[\"all\",\"queued\",\"running\",\"done\",\"failed\",\"timeout\",\"stopped\"]}}}",
        .execute = cap_lua_list_async_jobs_execute,
    },
    {
        .id = "lua_get_async_job",
        .name = "lua_get_async_job",
        .family = "automation",
        .description = "Get status, summary, and recent logs for a Lua async job by job_id or name.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"}}}",
        .execute = cap_lua_get_async_job_execute,
    },
    {
        .id = "lua_tail_async_job",
        .name = "lua_tail_async_job",
        .family = "automation",
        .description =
        "Read incremental logs for a Lua async job by job_id or name. Pass since_seq from the "
        "previous log_next_seq to continue reading only new log text.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\"},"
        "\"name\":{\"type\":\"string\"},\"since_seq\":{\"type\":\"integer\",\"minimum\":0},"
        "\"max_bytes\":{\"type\":\"integer\",\"minimum\":1}}}",
        .execute = cap_lua_tail_async_job_execute,
    },
    {
        .id = "lua_stop_async_job",
        .name = "lua_stop_async_job",
        .family = "automation",
        .description =
        "Stop a running Lua async job by job_id or name. MUST be called whenever the user asks "
        "to stop, cancel, quit or close an async script; replying without calling this leaves "
        "the job running. Cooperative; default wait 2000 ms.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"},\"wait_ms\":{\"type\":\"integer\",\"minimum\":1}}}",
        .execute = cap_lua_stop_async_job_execute,
    },
    {
        .id = "lua_stop_all_async_jobs",
        .name = "lua_stop_all_async_jobs",
        .family = "automation",
        .description =
        "Stop all running Lua async jobs, optionally filtered by exclusive group "
        "(e.g. exclusive='display'). MUST be called when the user asks to clear the screen, "
        "stop everything or cancel all background scripts.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
        "{\"type\":\"object\",\"properties\":{\"exclusive\":{\"type\":\"string\"},\"wait_ms\":{\"type\":\"integer\",\"minimum\":1}}}",
        .execute = cap_lua_stop_all_async_jobs_execute,
    },
};

static const claw_cap_group_t s_lua_group = {
    .group_id = "cap_lua",
    .descriptors = s_lua_descriptors,
    .descriptor_count = sizeof(s_lua_descriptors) / sizeof(s_lua_descriptors[0]),
.group_start = cap_lua_group_start,
};

esp_err_t cap_lua_register_group(void)
{
    if (claw_cap_group_exists(s_lua_group.group_id)) {
        return ESP_OK;
    }

    return claw_cap_register_group(&s_lua_group);
}
