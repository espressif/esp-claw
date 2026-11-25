/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lua_console.h"
#include "esp_console.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static esp_console_cmd_t command;
static unsigned submissions, cancellations, waits, tails;
static uint64_t tail_sequence;
static esp_err_t cancel_error;
static void context(const claw_execution_context_t *ctx)
{
    assert(ctx->source == CLAW_EXECUTION_CONSOLE && !strcmp(ctx->principal, "console"));
}

esp_err_t esp_console_cmd_register(const esp_console_cmd_t *cmd)
{
    command = *cmd;
    return ESP_OK;
}

const char *esp_err_to_name(esp_err_t error)
{
    (void)error;
    return "host";
}

esp_err_t claw_lua_runtime_submit(claw_lua_runtime_handle_t r, const claw_lua_request_t *req,
                                  const claw_execution_context_t *ctx, claw_lua_job_id_t id)
{
    (void)r;
    context(ctx);
    assert(req->code || req->path);
    ++submissions;
    strcpy(id, "job-1");
    return ESP_OK;
}

esp_err_t claw_lua_runtime_wait(claw_lua_runtime_handle_t r, const char *id, const claw_execution_context_t *ctx,
                                uint32_t ms, claw_lua_job_snapshot_t *out)
{
    (void)r;
    context(ctx);
    assert(!strcmp(id, "job-1") && ms <= 10000);
    ++waits;
    out->json = malloc(49154);
    assert(out->json);
    memset(out->json, 'x', 49152);
    out->json[49152] = '\0';
    return ESP_OK;
}

esp_err_t claw_lua_runtime_get(claw_lua_runtime_handle_t r, const char *id, const claw_execution_context_t *ctx,
                               claw_lua_job_snapshot_t *out)
{
    return claw_lua_runtime_wait(r, id, ctx, 0, out);
}

esp_err_t claw_lua_runtime_list(claw_lua_runtime_handle_t r, const claw_execution_context_t *ctx, char **out)
{
    (void)r;
    context(ctx);
    *out = strdup("[]");
    assert(*out);
    return ESP_OK;
}

esp_err_t claw_lua_runtime_tail(claw_lua_runtime_handle_t r, const char *id, const claw_execution_context_t *ctx,
                                uint64_t since, size_t bytes, char **out)
{
    (void)r;
    (void)id;
    context(ctx);
    assert(bytes <= 16384);
    tail_sequence = since;
    ++tails;
    *out = strdup("[]");
    assert(*out);
    return ESP_OK;
}

esp_err_t claw_lua_runtime_cancel(claw_lua_runtime_handle_t r, const char *id, const claw_execution_context_t *ctx)
{
    (void)r;
    (void)id;
    context(ctx);
    ++cancellations;
    return cancel_error;
}

void claw_lua_runtime_buffer_free(void *buffer)
{
    free(buffer);
}

void claw_lua_runtime_snapshot_free(claw_lua_job_snapshot_t *out)
{
    free(out->json);
    memset(out, 0, sizeof(*out));
}

static int run(int argc, const char **argv)
{
    return command.func_w_context(command.context, argc, (char **)argv);
}
#define RUN(...) run(sizeof((const char *[]){__VA_ARGS__}) / sizeof(char *), (const char *[]){__VA_ARGS__})
int main(void)
{
    assert(claw_lua_console_register(NULL) == ESP_ERR_INVALID_ARG);
    assert(claw_lua_console_register((claw_lua_runtime_handle_t)1) == ESP_OK);
    FILE *capture = tmpfile();
    assert(capture);
    fflush(stdout);
    int original = dup(STDOUT_FILENO);
    assert(original >= 0);
    assert(dup2(fileno(capture), STDOUT_FILENO) >= 0);
    assert(RUN("lua", "exec", "return 1", "{}", "4294967296") == 1 && !submissions);
    assert(RUN("lua", "exec", "return 1", "{}", "-1") == 1 && !submissions);
    assert(RUN("lua", "exec", "return 1") == 0 && submissions == 1 && waits == 1);
    fflush(stdout);
    long size = ftell(capture);
    assert(size > 49152);
    rewind(capture);
    char *output = malloc(size + 1);
    assert(output && fread(output, 1, size, capture) == (size_t)size);
    output[size] = 0;
    char *receipt = strstr(output, "Accepted Lua job job-1\n");
    assert(receipt && strlen(receipt + strlen("Accepted Lua job job-1\n")) == 49153);
    free(output);
    assert(RUN("lua", "tail", "job-1", "18446744073709551615", "16384") == 0 && tails == 1 &&
           tail_sequence == UINT64_MAX);
    assert(RUN("lua", "tail", "job-1", "18446744073709551616") == 1 && tails == 1);
    assert(RUN("lua", "tail", "job-1", "0", "0") == 1 && tails == 1);
    assert(RUN("lua", "stop", "job-1", "10001") == 1 && !cancellations);
    cancel_error = ESP_ERR_NOT_FOUND;
    assert(RUN("lua", "stop", "job-1") == 1 && cancellations == 1 && waits == 1);
    cancel_error = ESP_OK;
    assert(RUN("lua", "stop", "job-1", "0") == 0 && waits == 2);
    fflush(stdout);
    assert(dup2(original, STDOUT_FILENO) >= 0);
    close(original);
    fclose(capture);
    puts("PASS: console identity, 48 KiB output with prior acceptance, exact sequence and rejection before effects");
}
