/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Trusted host identity propagated across jobs and native module calls.
#pragma once
#include <stdint.h>

typedef enum {
    CLAW_EXECUTION_MODEL,
    CLAW_EXECUTION_ROUTER,
    CLAW_EXECUTION_CONSOLE,
    CLAW_EXECUTION_SERVICE,
    CLAW_EXECUTION_MCP,
} claw_execution_source_t;

typedef struct {
    claw_execution_source_t source;
    uint64_t session_id;
    uint64_t agent_id;
    uint64_t turn_id;
    uint64_t request_id;
    const char *principal;
    const char *tool_call_id;
    const char *channel;
    const char *chat_id;
    const char *correlation_id;
    const char *event_lane; // Optional trusted ordering lane for non-Session triggers.
    int64_t deadline_us;
    uint32_t event_hops; // Trusted router causal depth; inherited by Lua jobs.
} claw_execution_context_t;
