/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lua_console.h"
#include "esp_console.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LUA_CONSOLE_WAIT_MS 10000
#define LUA_CONSOLE_TAIL_BYTES 4096
#define LUA_CONSOLE_TAIL_MAX_BYTES (16 * 1024)
static const claw_execution_context_t console_context = {.source = CLAW_EXECUTION_CONSOLE, .approval_policy = CLAW_APPROVAL_ALLOW, .principal = "console"};

static bool decimal(const char *text, uint64_t max, uint64_t *out)
{
    *out = 0;
    if (!text || !*text) {
        return false;
    }
    for (const char *p = text; *p; ++p) {
        if (*p < '0' || *p > '9' || *out > (max - (*p - '0')) / 10) {
            return false;
        }
        *out = *out * 10 + *p - '0';
    }
    return true;
}

static int command(void *ctx, int argc, char **argv)
{
    claw_lua_runtime_handle_t runtime = ctx;
    esp_err_t err = ESP_ERR_INVALID_ARG;
    char *json = NULL;
    claw_lua_job_snapshot_t result = {0};
    if (argc < 2) {
        goto done;
    }
    const char *op = argv[1];
    if (!strcmp(op, "exec") || !strcmp(op, "run")) {
        if (argc < 3 || argc > 5) {
            goto done;
        }
        uint64_t timeout = 0;
        if (argc == 5 && !decimal(argv[4], UINT32_MAX, &timeout)) {
            goto done;
        }
        bool foreground = !strcmp(op, "exec");
        claw_lua_request_t request = {.code = foreground ? argv[2] : NULL,
                                      .path = foreground ? NULL : argv[2],
                                      .args_json = argc >= 4 ? argv[3] : "{}",
                                      .timeout_ms = timeout,
                                      .timeout_set = argc == 5
                                     };
        claw_lua_job_id_t id;
        err = claw_lua_runtime_submit(runtime, &request, &console_context, id);
        if (err != ESP_OK) {
            goto done;
        }
        // Print acceptance before waiting/serializing: a later output failure must
        // never encourage re-running a script whose side effects may have begun.
        printf("Accepted Lua job %s\n", id);
        err = claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, id, &console_context, foreground ? LUA_CONSOLE_WAIT_MS : 0, &result);
    } else if (!strcmp(op, "jobs")) {
        if (argc == 2) {
            err = claw_lua_runtime_list(runtime, &console_context, &json);
        } else if (argc == 3) {
            err = claw_lua_runtime_get(runtime, claw_lua_job_selector_guess(argv[2]), argv[2], &console_context, &result);
        }
    } else if (!strcmp(op, "tail")) {
        uint64_t since = 0, bytes = LUA_CONSOLE_TAIL_BYTES;
        if (argc < 3 || argc > 5 || (argc >= 4 && !decimal(argv[3], UINT64_MAX, &since)) ||
                (argc == 5 && (!decimal(argv[4], LUA_CONSOLE_TAIL_MAX_BYTES, &bytes) || !bytes))) {
            goto done;
        }
        err = claw_lua_runtime_tail(runtime, claw_lua_job_selector_guess(argv[2]), argv[2], &console_context, since, bytes, &json);
    } else if (!strcmp(op, "stop")) {
        uint64_t wait = 0;
        if (argc < 3 || argc > 4 || (argc == 4 && !decimal(argv[3], LUA_CONSOLE_WAIT_MS, &wait))) {
            goto done;
        }
        claw_lua_job_selector_t kind = claw_lua_job_selector_guess(argv[2]);
        if (wait == 0) {
            err = claw_lua_runtime_cancel(runtime, kind, argv[2], &console_context, &result);
        } else {
            // Avoid serializing a throwaway snapshot before waiting for the job to finish.
            claw_lua_job_state_t state;
            err = claw_lua_runtime_job_state(runtime, kind, argv[2], &console_context, &state);
            if (err == ESP_OK) {
                err = claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, state.job_id, &console_context, NULL);
            }
            if (err == ESP_OK) {
                err = claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, state.job_id, &console_context, wait, &result);
            }
        }
    }
done:
    if (json) {
        puts(json);
    }
    if (result.json) {
        puts(result.json);
    }
    if (err != ESP_OK) {
        if (err == ESP_ERR_NO_MEM && !result.json && result.job_id[0]) {
            printf("Lua cancel applied for job %s (status=%s), snapshot unavailable: %s\n",
                   result.job_id, claw_lua_job_status_name(result.status), esp_err_to_name(err));
        } else {
            printf("Lua operation failed: %s\n", esp_err_to_name(err));
        }
    }
    claw_lua_runtime_buffer_free(json);
    claw_lua_runtime_snapshot_free(&result);
    return err == ESP_OK ? 0 : 1;
}

esp_err_t claw_lua_console_register(claw_lua_runtime_handle_t runtime)
{
    if (!runtime) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_console_cmd_t cmd = {
        .command = "lua",
        .help = "Lua: exec <code> [args_json] [timeout_ms] | run <absolute_path> [args_json] [timeout_ms] | "
        "jobs [id_or_name] | tail <id_or_name> [since_seq] [max_bytes] | stop <id_or_name> [wait_ms]. "
        "Exec waits up to 10 s; a nonterminal receipt retains the job.",
        .func_w_context = command,
        .context = runtime
    };
    return esp_console_cmd_register(&cmd);
}
