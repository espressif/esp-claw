/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Application-owned session control and the sole consumer of its Rust streams.
#pragma once
#include "claw_agent.h"
#include "claw_execution_context.h"

typedef struct agent_host_t *agent_host_handle_t;
typedef claw_agent_tool_route_t agent_host_reply_route_t;

typedef enum {
    AGENT_HOST_STREAM,
    AGENT_HOST_RESPONDED,
    AGENT_HOST_DELETED,
} agent_host_event_kind_t;
typedef struct {
    agent_host_event_kind_t kind;
    uint32_t session_id;
    uint32_t turn_id;
    uint32_t request_id;
    const claw_agent_event_t *event;
    const agent_host_reply_route_t *route;
    const char *text; // Complete output at OUTPUT_END, otherwise NULL.
} agent_host_event_t;
// Synchronous, borrowed event data; called without service locks. Keep bounded.
// OUTPUT_END may return NOT_FINISHED only before accepting work: the host pins
// its bounded output/route and retries while other Sessions continue. Other
// errors are terminal. Accepted output is never automatically replayed.
// May use session APIs, but may not stop/delete this service from the callback.
typedef esp_err_t (*agent_host_event_cb_t)(const agent_host_event_t *event, void *user_ctx);
// Notification-only view, run before on_event in registration order. Return true
// to claim the event: later observers and on_event skip it. Pinned OUTPUT_END
// retries are not observed again. Keep bounded; must not call this service.
typedef bool (*agent_host_observer_cb_t)(const agent_host_event_t *event, void *user_ctx);
#define AGENT_HOST_MAX_OBSERVERS 4
typedef struct {
    agent_host_event_cb_t on_event; // Accepting sink; NULL drops unclaimed events.
    void *user_ctx;
    bool emit_output_deltas;   // Also observe fragments; OUTPUT_END still owns aggregation.
    size_t max_sessions;       // Tracked ownership records, 1..512.
    size_t max_streams;        // 1..max_sessions.
    size_t max_pending_inputs; // Per stream, 1..128.
    size_t max_output_bytes;   // Per stream, 1..256 KiB.
} agent_host_config_t;
#define AGENT_HOST_DEFAULT_CONFIG()                                                                                    \
    {                                                                                                                  \
        .max_sessions = 128, .max_streams = 32, .max_pending_inputs = 32, .max_output_bytes = 32 * 1024,               \
    }

typedef enum {
    AGENT_HOST_TURN_NONE,
    AGENT_HOST_TURN_SUCCEEDED,
    AGENT_HOST_TURN_FAILED,
    AGENT_HOST_TURN_CANCELLED,
    AGENT_HOST_TURN_INTERRUPTED,
} agent_host_turn_result_t;

typedef struct {
    size_t active_turns;
    size_t waiting_turns; // Subset of active_turns awaiting approval.
    agent_host_turn_result_t last_result;
    uint32_t completion_seq;
    int64_t completed_at_us; // esp_timer_get_time() clock.
} agent_host_activity_t;

// Rust AgentSystem is borrowed, initialized/started/stopped/deinitialized by host.
// Create may precede Rust init; no session calls until Rust start.
esp_err_t agent_host_create(const agent_host_config_t *config, agent_host_handle_t *out);
// Observer context is borrowed until removal; removal waits for an in-flight call.
esp_err_t agent_host_add_observer(agent_host_handle_t handle, agent_host_observer_cb_t cb, void *user_ctx);
esp_err_t agent_host_remove_observer(agent_host_handle_t handle, agent_host_observer_cb_t cb, void *user_ctx);
// Stops accepting calls, closes and drains owned streams. Timeout retains handle.
// Quiesce external callers first. Stop is terminal; delete after success.
esp_err_t agent_host_stop(agent_host_handle_t handle, uint32_t timeout_ms);
esp_err_t agent_host_delete(agent_host_handle_t handle);
// Snapshot of observed turns across owned streams. The result describes the turn
// that last returned the host to idle, and expires as soon as another turn starts.
// Returns ESP_ERR_NOT_FINISHED immediately on lock contention. The caller keeps
// the service alive through the call; out is written only on success.
esp_err_t agent_host_try_get_activity(agent_host_handle_t handle, agent_host_activity_t *out);
esp_err_t agent_host_session_create(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                            claw_agent_session_persistence_t persistence, uint32_t *out_id);
esp_err_t agent_host_session_open(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                          uint32_t id);
esp_err_t agent_host_session_list(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                          uint32_t *ids, size_t capacity, size_t *count);
// submit queues a new turn; input interrupts before submit, or responds when request_id != 0.
esp_err_t agent_host_session_submit(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                            uint32_t id, const char *text);
esp_err_t agent_host_session_input(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                           uint32_t id, uint32_t request_id, const char *text);
typedef struct {
    bool (*stop_requested)(void *ctx);
    void *stop_ctx;
    int64_t deadline_us;
    void (*complete)(esp_err_t result, void *ctx);
    void *complete_ctx;
} agent_host_input_control_t;
// ESP_OK copies text into Rust and transfers exactly one completion callback.
// Completion means actor acceptance, not turn completion. One pending receipt
// per session; legacy input shares this exclusion and the Rust input quota.
// NOT_FINISHED means a busy service/runtime lock or a pending input receipt;
// no ownership transferred, so the caller may retry within its deadline.
// Caller retains callback/control context until completion, even after cancel.
// Control/completion callbacks run without service locks; they may query/session
// reenter but must remain bounded and may not stop/delete this service.
esp_err_t agent_host_session_input_async(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                        uint32_t id, uint32_t request_id, const char *text,
                                        const agent_host_input_control_t *control);
esp_err_t agent_host_session_respond(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                             uint32_t id, uint32_t request_id, const char *text);
esp_err_t agent_host_session_interrupt(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                               uint32_t id);
esp_err_t agent_host_session_cancel(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                            uint32_t id);
esp_err_t agent_host_session_close(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                           uint32_t id);
esp_err_t agent_host_session_delete(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                            uint32_t id);
// Host-only lookup for actual tool execution. Never substitutes the last chat.
esp_err_t agent_host_get_route(agent_host_handle_t handle, uint32_t id, uint32_t turn_id,
                                       agent_host_reply_route_t *out);

// Resolve a real turn's reply route without blocking the Rust cooperative executor.
// ESP_OK transfers callback ownership: callback runs exactly once (possibly during this call).
// Other returns do not consume user_ctx. Route is borrowed only during callback.
// ESP_ERR_NOT_FINISHED means the service mutex is busy; retry asynchronously.
// At most 32 pending resolutions; unknown/past/closed turns fail, never use a recent chat.
// A newly starting turn may wait up to 2 seconds for the stream owner to observe it.
typedef claw_agent_tool_route_cb_t claw_agent_route_cb_t;
esp_err_t agent_host_resolve_route(agent_host_handle_t handle, uint32_t session_id, uint32_t turn_id,
                                           claw_agent_route_cb_t callback, void *user_ctx);
