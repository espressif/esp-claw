/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "claw_lua_console.h"
#include "esp_console.h"
#include "unity.h"

#define CONSOLE_FAKE_RUNTIME  ((claw_lua_runtime_handle_t)1)
#define CONSOLE_JOB_ID        "job-1"
#define CONSOLE_RESULT_BYTES  49152
#define CONSOLE_MAX_WAIT_MS   10000
#define CONSOLE_MAX_TAIL      16384
#define CONSOLE_RECEIPT       "Accepted Lua job " CONSOLE_JOB_ID "\n"

// The runtime API is wrapped for the whole app; only this case swaps in the fakes.
static bool s_fake;
static esp_console_cmd_t s_command;
static unsigned s_submissions, s_cancellations, s_waits, s_tails;
static uint64_t s_tail_sequence;
static esp_err_t s_cancel_error;

static void check_context(const claw_execution_context_t *ctx)
{
    assert(ctx->source == CLAW_EXECUTION_CONSOLE && !strcmp(ctx->principal, "console"));
}

esp_err_t __real_esp_console_cmd_register(const esp_console_cmd_t *cmd);
esp_err_t __wrap_esp_console_cmd_register(const esp_console_cmd_t *cmd)
{
    if (!s_fake) {
        return __real_esp_console_cmd_register(cmd);
    }
    s_command = *cmd;
    return ESP_OK;
}

esp_err_t __real_claw_lua_runtime_submit(claw_lua_runtime_handle_t r, const claw_lua_request_t *req,
                                         const claw_execution_context_t *ctx, claw_lua_job_id_t id);
esp_err_t __wrap_claw_lua_runtime_submit(claw_lua_runtime_handle_t r, const claw_lua_request_t *req,
                                         const claw_execution_context_t *ctx, claw_lua_job_id_t id)
{
    if (!s_fake) {
        return __real_claw_lua_runtime_submit(r, req, ctx, id);
    }
    check_context(ctx);
    assert(req->code || req->path);
    ++s_submissions;
    strcpy(id, CONSOLE_JOB_ID);
    return ESP_OK;
}

esp_err_t __real_claw_lua_runtime_wait(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                       const claw_execution_context_t *ctx, uint32_t ms, claw_lua_job_snapshot_t *out);
esp_err_t __wrap_claw_lua_runtime_wait(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                       const claw_execution_context_t *ctx, uint32_t ms, claw_lua_job_snapshot_t *out)
{
    if (!s_fake) {
        return __real_claw_lua_runtime_wait(r, kind, key, ctx, ms, out);
    }
    check_context(ctx);
    assert(kind == CLAW_LUA_JOB_BY_ID && !strcmp(key, CONSOLE_JOB_ID) && ms <= CONSOLE_MAX_WAIT_MS);
    ++s_waits;
    memset(out, 0, sizeof(*out));
    strcpy(out->job_id, CONSOLE_JOB_ID);
    out->status = CLAW_LUA_JOB_DONE;
    out->json = malloc(CONSOLE_RESULT_BYTES + 1);
    assert(out->json);
    memset(out->json, 'x', CONSOLE_RESULT_BYTES);
    out->json[CONSOLE_RESULT_BYTES] = '\0';
    return ESP_OK;
}

esp_err_t __real_claw_lua_runtime_get(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                      const claw_execution_context_t *ctx, claw_lua_job_snapshot_t *out);
esp_err_t __wrap_claw_lua_runtime_get(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                      const claw_execution_context_t *ctx, claw_lua_job_snapshot_t *out)
{
    if (!s_fake) {
        return __real_claw_lua_runtime_get(r, kind, key, ctx, out);
    }
    return __wrap_claw_lua_runtime_wait(r, kind, key, ctx, 0, out);
}

esp_err_t __real_claw_lua_runtime_list(claw_lua_runtime_handle_t r, const claw_execution_context_t *ctx, char **out);
esp_err_t __wrap_claw_lua_runtime_list(claw_lua_runtime_handle_t r, const claw_execution_context_t *ctx, char **out)
{
    if (!s_fake) {
        return __real_claw_lua_runtime_list(r, ctx, out);
    }
    check_context(ctx);
    *out = strdup("[]");
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t __real_claw_lua_runtime_tail(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                       const claw_execution_context_t *ctx, uint64_t since, size_t bytes, char **out);
esp_err_t __wrap_claw_lua_runtime_tail(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                       const claw_execution_context_t *ctx, uint64_t since, size_t bytes, char **out)
{
    if (!s_fake) {
        return __real_claw_lua_runtime_tail(r, kind, key, ctx, since, bytes, out);
    }
    check_context(ctx);
    assert(bytes <= CONSOLE_MAX_TAIL);
    s_tail_sequence = since;
    ++s_tails;
    *out = strdup("[]");
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t __real_claw_lua_runtime_job_state(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                            const claw_execution_context_t *ctx, claw_lua_job_state_t *out);
esp_err_t __wrap_claw_lua_runtime_job_state(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                            const claw_execution_context_t *ctx, claw_lua_job_state_t *out)
{
    if (!s_fake) {
        return __real_claw_lua_runtime_job_state(r, kind, key, ctx, out);
    }
    check_context(ctx);
    assert(!strcmp(key, CONSOLE_JOB_ID));
    strcpy(out->job_id, CONSOLE_JOB_ID);
    out->status = CLAW_LUA_JOB_RUNNING;
    return ESP_OK;
}

esp_err_t __real_claw_lua_runtime_cancel(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                         const claw_execution_context_t *ctx, claw_lua_job_snapshot_t *out);
esp_err_t __wrap_claw_lua_runtime_cancel(claw_lua_runtime_handle_t r, claw_lua_job_selector_t kind, const char *key,
                                         const claw_execution_context_t *ctx, claw_lua_job_snapshot_t *out)
{
    if (!s_fake) {
        return __real_claw_lua_runtime_cancel(r, kind, key, ctx, out);
    }
    check_context(ctx);
    ++s_cancellations;
    if (s_cancel_error == ESP_OK && out) {
        memset(out, 0, sizeof(*out));
        strcpy(out->job_id, CONSOLE_JOB_ID);
        out->status = CLAW_LUA_JOB_STOPPING;
        out->json = malloc(CONSOLE_RESULT_BYTES + 1);
        assert(out->json);
        memset(out->json, 'x', CONSOLE_RESULT_BYTES);
        out->json[CONSOLE_RESULT_BYTES] = '\0';
        out->length = CONSOLE_RESULT_BYTES;
    }
    return s_cancel_error;
}

static int run_command(int argc, const char **argv)
{
    return s_command.func_w_context(s_command.context, argc, (char **)argv);
}
#define RUN(...) run_command(sizeof((const char *[]){__VA_ARGS__}) / sizeof(char *), (const char *[]){__VA_ARGS__})

TEST_CASE("console keeps its identity, prints the receipt first and rejects before effects", "[console]")
{
    s_fake = true;
    s_submissions = s_cancellations = s_waits = s_tails = 0;
    s_cancel_error = ESP_OK;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_lua_console_register(NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_console_register(CONSOLE_FAKE_RUNTIME));
    FILE *capture = tmpfile();
    TEST_ASSERT_NOT_NULL(capture);
    fflush(stdout);
    int original = dup(STDOUT_FILENO);
    TEST_ASSERT_TRUE(original >= 0);
    TEST_ASSERT_TRUE(dup2(fileno(capture), STDOUT_FILENO) >= 0);
    // No Unity assertion may run while stdout is redirected; results are checked after it is restored.
    int rc[4];
    rc[0] = RUN("lua", "exec", "return 1", "{}", "4294967296");
    rc[1] = RUN("lua", "exec", "return 1", "{}", "-1");
    unsigned rejected_submissions = s_submissions;
    rc[2] = RUN("lua", "exec", "return 1");
    unsigned exec_submissions = s_submissions, exec_waits = s_waits;
    fflush(stdout);
    long size = ftell(capture);
    int restored = dup2(original, STDOUT_FILENO);
    close(original);
    rc[3] = restored;
    TEST_ASSERT_TRUE(restored >= 0);
    TEST_ASSERT_EQUAL(1, rc[0]);
    TEST_ASSERT_EQUAL(1, rc[1]);
    TEST_ASSERT_EQUAL(0, rejected_submissions);
    TEST_ASSERT_EQUAL(0, rc[2]);
    TEST_ASSERT_EQUAL(1, exec_submissions);
    TEST_ASSERT_EQUAL(1, exec_waits);
    TEST_ASSERT_TRUE(size > CONSOLE_RESULT_BYTES);
    rewind(capture);
    char *output = malloc((size_t)size + 1);
    TEST_ASSERT_NOT_NULL(output);
    TEST_ASSERT_EQUAL((size_t)size, fread(output, 1, (size_t)size, capture));
    output[size] = '\0';
    fclose(capture);
    char *receipt = strstr(output, CONSOLE_RECEIPT);
    TEST_ASSERT_NOT_NULL(receipt);
    TEST_ASSERT_EQUAL(CONSOLE_RESULT_BYTES + 1, strlen(receipt + strlen(CONSOLE_RECEIPT)));
    free(output);

    TEST_ASSERT_EQUAL(0, RUN("lua", "tail", CONSOLE_JOB_ID, "18446744073709551615", "16384"));
    TEST_ASSERT_TRUE(s_tails == 1 && s_tail_sequence == UINT64_MAX);
    TEST_ASSERT_EQUAL(1, RUN("lua", "tail", CONSOLE_JOB_ID, "18446744073709551616"));
    TEST_ASSERT_EQUAL(1, RUN("lua", "tail", CONSOLE_JOB_ID, "0", "0"));
    TEST_ASSERT_EQUAL(1, s_tails);
    TEST_ASSERT_EQUAL(1, RUN("lua", "stop", CONSOLE_JOB_ID, "10001"));
    TEST_ASSERT_EQUAL(0, s_cancellations);
    s_cancel_error = ESP_ERR_NOT_FOUND;
    TEST_ASSERT_EQUAL(1, RUN("lua", "stop", CONSOLE_JOB_ID));
    TEST_ASSERT_TRUE(s_cancellations == 1 && s_waits == 1);
    s_cancel_error = ESP_OK;
    TEST_ASSERT_EQUAL(0, RUN("lua", "stop", CONSOLE_JOB_ID, "0"));
    TEST_ASSERT_TRUE(s_cancellations == 2 && s_waits == 1);
    TEST_ASSERT_EQUAL(0, RUN("lua", "stop", CONSOLE_JOB_ID, "50"));
    TEST_ASSERT_TRUE(s_cancellations == 3 && s_waits == 2);
    s_fake = false;
}
