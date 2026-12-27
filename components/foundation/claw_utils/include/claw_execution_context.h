/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Trusted execution origin for jobs and native module calls
 */
typedef enum {
    CLAW_EXECUTION_MODEL,   /*!< Initiated by an LLM tool call */
    CLAW_EXECUTION_ROUTER,  /*!< Initiated by an event router action */
    CLAW_EXECUTION_CONSOLE, /*!< Initiated from the interactive console */
    CLAW_EXECUTION_SERVICE, /*!< Initiated by a native background service */
    CLAW_EXECUTION_MCP,     /*!< Initiated by an MCP request */
} claw_execution_source_t;

/** @brief Host policy for critical operations. Zero-initialized contexts fail closed. */
typedef enum {
    CLAW_APPROVAL_DENY = 0, /*!< Reject even if a callback is installed */
    CLAW_APPROVAL_ASK,      /*!< Require a one-shot decision from the host */
    CLAW_APPROVAL_ALLOW,    /*!< Trusted execution without a prompt */
} claw_approval_policy_t;

/**
 * @brief Trusted host identity propagated across jobs and native module calls
 */
typedef struct {
    claw_execution_source_t source; /*!< Execution origin */
    claw_approval_policy_t approval_policy; /*!< Selected by the host, never by Lua */
    uint64_t session_id;            /*!< Numeric session ID, or 0 if not session-scoped */
    uint64_t agent_id;              /*!< Numeric agent ID, or 0 if not applicable */
    uint64_t turn_id;               /*!< Numeric turn ID, or 0 if not applicable */
    uint64_t request_id;            /*!< Numeric request ID, or 0 if not applicable */
    const char *principal;          /*!< Borrowed principal identifier, or NULL */
    const char *tool_call_id;       /*!< Borrowed tool call identifier, or NULL */
    const char *channel;            /*!< Borrowed IM channel name, or NULL */
    const char *chat_id;            /*!< Borrowed chat identifier, or NULL */
    const char *correlation_id;     /*!< Borrowed correlation identifier, or NULL */
    const char *event_lane;         /*!< Optional trusted ordering lane for non-session triggers, or NULL */
    int64_t deadline_us;            /*!< Absolute deadline in esp_timer_get_time() microseconds, or 0 if unbounded */
    uint32_t event_hops;            /*!< Trusted router causal depth, inherited by Lua jobs */
} claw_execution_context_t;

#ifdef __cplusplus
}
#endif
