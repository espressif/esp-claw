/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_agent.h"
#include "claw_execution_context.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Agent host service handle
 *
 *        Application-owned session controller and the sole consumer of its Rust session event
 *        streams. Tracks session ownership, pending reply routes, and stream polling.
 */
typedef struct agent_host_t *agent_host_handle_t;

/**
 * @brief Reply route associated with an Agent session turn
 */
typedef claw_agent_tool_route_t agent_host_reply_route_t;

/**
 * @brief Event kinds emitted by the Agent host service
 */
typedef enum {
    AGENT_HOST_STREAM,    /*!< Event received from an open Rust session stream; details in event */
    AGENT_HOST_RESPONDED, /*!< Pending input request was answered */
    AGENT_HOST_DELETED,   /*!< Session was deleted */
} agent_host_event_kind_t;

/**
 * @brief Borrowed event view passed to Agent host callbacks and observers
 */
typedef struct {
    agent_host_event_kind_t kind;          /*!< Host event discriminator */
    uint32_t session_id;                   /*!< Numeric session identifier */
    uint32_t turn_id;                      /*!< Active turn identifier, or 0 when outside a turn */
    uint16_t approval_code;                /*!< Short code for this operation only */
    uint32_t request_id;                   /*!< Pending or answered input request id, or 0 */
    const claw_agent_event_t *event;       /*!< Borrowed underlying Rust event for AGENT_HOST_STREAM; NULL otherwise */
    const agent_host_reply_route_t *route; /*!< Borrowed reply route for the turn; NULL for non-stream notices */
    const char *text;                      /*!< Complete aggregated output text at OUTPUT_END; NULL otherwise */
} agent_host_event_t;

/**
 * @brief Primary event sink callback for unclaimed Agent host events
 *
 *        Called synchronously with borrowed event data and without service locks held. Keep
 *        execution bounded. For OUTPUT_END, returning ESP_ERR_NOT_FINISHED before accepting work
 *        causes the host to pin the bounded output and route and retry later while other sessions
 *        continue; any other error is terminal. Accepted output is never automatically replayed.
 *
 * @note May call session APIs, but must not call agent_host_stop() or agent_host_delete().
 *
 * @param[in] event     Borrowed host event view
 * @param[in] user_ctx  User context from agent_host_config_t::user_ctx
 *
 * @return
 *       - ESP_OK                Event accepted
 *       - ESP_ERR_NOT_FINISHED  Transient backpressure on OUTPUT_END before accepting work; host retries
 *       - Others                Terminal delivery failure
 */
typedef esp_err_t (*agent_host_event_cb_t)(const agent_host_event_t *event, void *user_ctx);

/**
 * @brief Observer callback invoked before the primary event sink in registration order
 *
 *        Returning true claims the event so later observers and on_event skip it. Pinned OUTPUT_END
 *        retries are not observed again.
 *
 * @note Keep execution bounded; must not call into this agent_host service.
 *
 * @param[in] event     Borrowed host event view
 * @param[in] user_ctx  User context supplied to agent_host_add_observer()
 *
 * @return
 *       - true   Event claimed; stop further observer and on_event delivery
 *       - false  Event not claimed; continue delivery
 */
typedef bool (*agent_host_observer_cb_t)(const agent_host_event_t *event, void *user_ctx);

/**
 * @brief Maximum number of simultaneously registered event observers
 */
#define AGENT_HOST_MAX_OBSERVERS 4

/**
 * @brief Configuration for creating an Agent host service
 */
typedef struct {
    agent_host_event_cb_t on_event; /*!< Accepting sink for unclaimed events; NULL drops unclaimed events */
    void *user_ctx;                 /*!< User context passed to on_event */
    bool emit_output_deltas;        /*!< Emit OUTPUT_DELTA fragments to observers/sink; OUTPUT_END still owns aggregation */
    size_t max_sessions;            /*!< Maximum tracked session ownership records, 1..512 */
    size_t max_streams;             /*!< Maximum simultaneously open streams, 1..max_sessions */
    size_t max_pending_inputs;      /*!< Maximum queued input routes per stream, 1..128 */
    size_t max_output_bytes;        /*!< Maximum aggregated output bytes per stream, 1..256 KiB */
} agent_host_config_t;

/**
 * @brief Default initializer for agent_host_config_t
 */
#define AGENT_HOST_DEFAULT_CONFIG()                                                                                    \
    {                                                                                                                  \
        .max_sessions = 128, .max_streams = 32, .max_pending_inputs = 32, .max_output_bytes = 32 * 1024,               \
    }

/**
 * @brief Outcome of the most recently completed turn when the host returned to idle
 */
typedef enum {
    AGENT_HOST_TURN_NONE,        /*!< No completed idle turn result recorded (or a new turn has started) */
    AGENT_HOST_TURN_SUCCEEDED,   /*!< Turn completed without error, cancellation, or interruption */
    AGENT_HOST_TURN_FAILED,      /*!< Turn failed with an error or output overflow */
    AGENT_HOST_TURN_CANCELLED,   /*!< Turn was cancelled or closed before completion */
    AGENT_HOST_TURN_INTERRUPTED, /*!< Turn was gracefully interrupted */
} agent_host_turn_result_t;

/**
 * @brief Point-in-time snapshot of turn activity across owned streams
 */
typedef struct {
    size_t active_turns;                  /*!< Number of currently active turns */
    size_t waiting_turns;                 /*!< Subset of active_turns waiting for input approval */
    size_t active_subagents;              /*!< Number of currently active child subagents */
    agent_host_turn_result_t last_result; /*!< Result of the turn that last returned the host to idle */
    uint32_t completion_seq;              /*!< Monotonic counter incremented on each idle transition */
    int64_t completed_at_us;              /*!< Timestamp of last idle transition on esp_timer_get_time() clock */
} agent_host_activity_t;

/**
 * @brief Create an Agent host service and start its event polling worker
 *
 *        The Rust AgentSystem is borrowed and managed (init/start/stop/deinit) by the application.
 *        Creation may precede claw_agent_init(), but session APIs require claw_agent_start().
 *
 * @param[in]  config  Host configuration, copied by the service
 * @param[out] out     Created host handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config or out is NULL, or configured limits are out of range
 *       - ESP_ERR_NO_MEM       Out of memory or failed to create worker task
 */
esp_err_t agent_host_create(const agent_host_config_t *config, agent_host_handle_t *out);

/**
 * @brief Register an event observer
 *
 *        The observer context is borrowed until removed with agent_host_remove_observer().
 *
 * @param[in] handle    Agent host handle
 * @param[in] cb        Observer callback
 * @param[in] user_ctx  Borrowed context passed to cb
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or cb is NULL
 *       - ESP_ERR_NO_MEM       Observer table is full (AGENT_HOST_MAX_OBSERVERS)
 */
esp_err_t agent_host_add_observer(agent_host_handle_t handle, agent_host_observer_cb_t cb, void *user_ctx);

/**
 * @brief Remove a previously registered event observer
 *
 *        Waits for any in-flight observer invocation to return before removing the entry.
 *
 * @param[in] handle    Agent host handle
 * @param[in] cb        Observer callback to remove
 * @param[in] user_ctx  Matching user context passed to agent_host_add_observer()
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or cb is NULL
 *       - ESP_ERR_NOT_FOUND    Matching observer entry is not registered
 */
esp_err_t agent_host_remove_observer(agent_host_handle_t handle, agent_host_observer_cb_t cb, void *user_ctx);

/**
 * @brief Stop accepting session calls, close owned streams, and drain the worker task
 *
 *        Stop is terminal; call agent_host_delete() after ESP_OK. On timeout the handle is
 *        retained so the caller may retry.
 *
 * @note Quiesce external callers first. Must not be called from a host callback.
 *
 * @param[in] handle      Agent host handle
 * @param[in] timeout_ms  Maximum time to wait for the worker task to exit, in milliseconds
 *
 * @return
 *       - ESP_OK                 Worker stopped and drained
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Called from a host event, observer, or route callback
 *       - ESP_ERR_TIMEOUT        Worker did not exit before timeout_ms
 */
esp_err_t agent_host_stop(agent_host_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Delete a stopped Agent host service
 *
 * @param[in] handle  Agent host handle; NULL is ignored
 *
 * @return
 *       - ESP_OK                 On success, or handle is NULL
 *       - ESP_ERR_INVALID_STATE  Worker is still running or called from a host callback
 */
esp_err_t agent_host_delete(agent_host_handle_t handle);

/**
 * @brief Nonblockingly snapshot observed turn activity across owned streams
 *
 *        last_result describes the turn that last returned the host to idle and clears as soon as
 *        another turn starts. out is written only on ESP_OK.
 *
 * @note The caller must keep handle alive for the duration of the call.
 *
 * @param[in]  handle  Agent host handle
 * @param[out] out     Activity snapshot
 *
 * @return
 *       - ESP_OK                 Snapshot written to out
 *       - ESP_ERR_INVALID_ARG    handle or out is NULL
 *       - ESP_ERR_NOT_FINISHED   Service lock is contended; caller may retry later
 *       - ESP_ERR_INVALID_STATE  Service is stopping
 */
esp_err_t agent_host_try_get_activity(agent_host_handle_t handle, agent_host_activity_t *out);

/**
 * @brief Create a numeric session owned by the caller's execution context
 *
 * @param[in]  handle       Agent host handle
 * @param[in]  ctx          Trusted execution context
 * @param[in]  persistence  Session persistence mode
 * @param[out] out_id       Created non-zero session identifier
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, ctx, out_id, or persistence is invalid
 *       - ESP_ERR_INVALID_STATE  Service is stopping or Rust runtime is not started
 *       - ESP_ERR_NO_MEM         Session table full or out of memory
 *       - Others                 Error from claw_agent_session_create()
 */
esp_err_t agent_host_session_create(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                    claw_agent_session_persistence_t persistence, uint32_t *out_id);

/**
 * @brief Open and start polling a session's event stream
 *
 *        Opening a session that is already open for an authorized caller succeeds as a no-op.
 *
 * @param[in] handle  Agent host handle
 * @param[in] ctx     Trusted execution context
 * @param[in] id      Non-zero session identifier
 *
 * @return
 *       - ESP_OK                 Session stream is open
 *       - ESP_ERR_INVALID_ARG    handle, ctx, or id is invalid
 *       - ESP_ERR_NOT_ALLOWED    Caller is not authorized for this session
 *       - ESP_ERR_INVALID_STATE  Service is stopping, session is closing/deleted, or Rust state error
 *       - ESP_ERR_NO_MEM         max_streams or max_sessions reached, or out of memory
 *       - Others                 Error from claw_agent_session_open()
 */
esp_err_t agent_host_session_open(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                  uint32_t id);

/**
 * @brief List live session identifiers visible to the caller's execution context
 *
 *        Restricted callers (MODEL/MCP) only see sessions they own; unrestricted callers see all
 *        live sessions from the Rust runtime.
 *
 * @param[in]  handle    Agent host handle
 * @param[in]  ctx       Trusted execution context
 * @param[out] ids       Output array for session ids; may be NULL only when capacity is 0
 * @param[in]  capacity  Number of entries available in ids
 * @param[out] count     Total number of visible live sessions
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, ctx, or count is invalid, or ids is NULL while capacity > 0
 *       - ESP_ERR_INVALID_STATE  Service is stopping or Rust runtime is not started
 *       - ESP_ERR_INVALID_SIZE   capacity is smaller than count
 *       - Others                 Error from claw_agent_session_list()
 */
esp_err_t agent_host_session_list(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                  uint32_t *ids, size_t capacity, size_t *count);

/**
 * @brief Queue a new user turn message on an open session
 *
 * @param[in] handle  Agent host handle
 * @param[in] ctx     Trusted execution context carrying optional reply route metadata
 * @param[in] id      Non-zero open session identifier
 * @param[in] text    Non-NULL UTF-8 prompt string
 *
 * @return
 *       - ESP_OK                 Message queued
 *       - ESP_ERR_INVALID_ARG    handle, ctx, id, or text is invalid
 *       - ESP_ERR_INVALID_SIZE   Route fields exceed capacity or channel/chat_id are mismatched
 *       - ESP_ERR_NOT_ALLOWED    Caller is not authorized for this session
 *       - ESP_ERR_INVALID_STATE  Service is stopping or session is not open
 *       - ESP_ERR_NOT_FINISHED   An asynchronous input receipt is already pending on this session
 *       - ESP_ERR_NO_MEM         max_pending_inputs reached or out of memory
 *       - Others                 Error from claw_agent_session_submit()
 */
esp_err_t agent_host_session_submit(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                    uint32_t id, const char *text);

/**
 * @brief Submit input to an open session, interrupting first or answering a pending request
 *
 *        When request_id is 0, interrupts the active turn before submitting text; when request_id
 *        is non-zero, delegates to agent_host_session_respond().
 *
 * @param[in] handle      Agent host handle
 * @param[in] ctx         Trusted execution context
 * @param[in] id          Non-zero open session identifier
 * @param[in] request_id  0 to interrupt and submit a new turn, or pending input request id
 * @param[in] text        Non-NULL UTF-8 message or response string
 *
 * @return
 *       - ESP_OK                 Input accepted
 *       - ESP_ERR_INVALID_ARG    handle, ctx, id, or text is invalid
 *       - ESP_ERR_INVALID_SIZE   Route fields invalid (when request_id is 0)
 *       - ESP_ERR_NOT_ALLOWED    Caller is not authorized for this session
 *       - ESP_ERR_INVALID_STATE  Service is stopping, session is not open, or request_id is stale
 *       - ESP_ERR_NOT_FINISHED   An asynchronous input receipt is already pending (when request_id is 0)
 *       - ESP_ERR_NO_MEM         max_pending_inputs reached or out of memory
 *       - Others                 Error from claw_agent_session_interrupt(), claw_agent_session_submit(),
 *                                or claw_agent_session_respond()
 */
esp_err_t agent_host_session_input(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                   uint32_t id, uint32_t request_id, const char *text);

/**
 * @brief Control and completion callbacks for agent_host_session_input_async()
 */
typedef struct {
    const char *sender_id;                   /*!< Native IM sender, copied during admission */
    bool (*stop_requested)(void *ctx);       /*!< Optional cancellation predicate polled without service locks */
    void *stop_ctx;                          /*!< Context passed to stop_requested */
    int64_t deadline_us;                     /*!< Optional absolute deadline on esp_timer_get_time() clock; 0 for none */
    void (*complete)(esp_err_t result, void *ctx); /*!< Required completion callback reporting actor acceptance result */
    void *complete_ctx;                      /*!< Context passed to complete */
} agent_host_input_control_t;

/**
 * @brief Begin nonblocking input admission on an open session
 *
 *        On ESP_OK, text is copied into Rust and ownership of exactly one control->complete()
 *        callback is transferred. Completion reports actor acceptance, not turn completion. At most
 *        one pending input receipt is allowed per session; synchronous input shares this exclusion and
 *        the Rust input quota. On ESP_ERR_NOT_FINISHED, no ownership is transferred and the caller
 *        may retry within its deadline.
 *
 * @note Caller must keep control callback contexts alive until control->complete() runs, even after
 *       cancellation. Control and completion callbacks run without service locks, may reenter query
 *       or session APIs, must remain bounded, and must not call agent_host_stop() or agent_host_delete().
 *
 * @param[in] handle      Agent host handle
 * @param[in] ctx         Trusted execution context
 * @param[in] id          Non-zero open session identifier
 * @param[in] request_id  0 to atomically interrupt/append, or pending input request id to respond to
 * @param[in] text        Non-NULL UTF-8 input text
 * @param[in] control     Non-NULL control and completion callbacks (copied on ESP_OK)
 *
 * @return
 *       - ESP_OK                 Admission started; control->complete() will be invoked once
 *       - ESP_ERR_INVALID_ARG    handle, ctx, id, text, control, or control->complete is invalid
 *       - ESP_ERR_NOT_ALLOWED    Caller is not authorized for this session
 *       - ESP_ERR_INVALID_STATE  stop_requested() is true, service is stopping, session is not open, or request_id is stale
 *       - ESP_ERR_NOT_FINISHED   Service/runtime lock is busy or session already has a pending input receipt
 *       - ESP_ERR_TIMEOUT        control->deadline_us has already expired
 *       - ESP_ERR_INVALID_SIZE   Route fields invalid or text exceeds 64 KiB
 *       - ESP_ERR_NO_MEM         max_pending_inputs, allocation, or Rust input quota exhausted
 *       - Others                 Error from claw_agent_session_input_begin()
 */
esp_err_t agent_host_session_input_async(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                         uint32_t id, uint32_t request_id, const char *text,
                                         const agent_host_input_control_t *control);

/**
 * @brief Respond to a pending INPUT_REQUESTED event on an open session
 *
 * @param[in] handle      Agent host handle
 * @param[in] ctx         Trusted execution context
 * @param[in] id          Non-zero open session identifier
 * @param[in] request_id  Non-zero request identifier matching the active input request
 * @param[in] text        Non-NULL UTF-8 response string
 *
 * @return
 *       - ESP_OK                 Response accepted and AGENT_HOST_RESPONDED emitted
 *       - ESP_ERR_INVALID_ARG    handle, ctx, id, request_id, or text is invalid
 *       - ESP_ERR_NOT_ALLOWED    Caller is not authorized for this session
 *       - ESP_ERR_INVALID_STATE  Service is stopping, session is not open, input is pending, or request_id mismatches
 *       - Others                 Error from claw_agent_session_respond()
 */
esp_err_t agent_host_session_respond(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                     uint32_t id, uint32_t request_id, const char *text);

/**
 * @brief Snapshot of one live operation for an interactive client
 */
typedef struct {
    uint32_t request_id; /*!< Single-use session request identifier */
    uint16_t code;       /*!< Random confirmation code */
    char api[64];        /*!< Fully qualified operation name */
    char arguments[384]; /*!< Complete validated arguments, never truncated */
} agent_host_operation_t;

/**
 * @brief Copy the session's currently actionable operation
 * @param[in] handle  Agent host handle
 * @param[in] id  Session identifier
 * @param[out] out  Snapshot valid only on success
 * @return True if an operation is waiting for input
 */
bool agent_host_session_operation(agent_host_handle_t handle, uint32_t id, agent_host_operation_t *out);

/**
 * @brief Respond directly from a trusted IM ingress before routing or text transformation
 *
 * @param[in] handle  Agent host handle
 * @param[in] channel  Nonempty channel of the incoming reply
 * @param[in] chat_id  Nonempty chat of the incoming reply
 * @param[in] sender_id  Original IM identity or Web client identifier
 * @param[in] id  Open session identifier
 * @param[in] request_id  Active input request identifier
 * @param[in] text  Original user reply
 * @return
 *       - ESP_OK  Response accepted
 *       - ESP_ERR_INVALID_ARG  Invalid arguments
 *       - ESP_ERR_NOT_ALLOWED  Reply route mismatch
 *       - ESP_ERR_INVALID_STATE  Request is stale or not ready
 *       - Others  Error from claw_agent_session_respond()
 */
esp_err_t agent_host_session_respond_im(agent_host_handle_t handle, const char *channel, const char *chat_id, const char *sender_id,
                                        uint32_t id, uint32_t request_id, const char *text);

/**
 * @brief Request graceful interruption of the active foreground turn in a session
 *
 * @param[in] handle  Agent host handle
 * @param[in] ctx     Trusted execution context
 * @param[in] id      Non-zero open session identifier
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, ctx, or id is invalid
 *       - ESP_ERR_NOT_ALLOWED    Caller is not authorized for this session
 *       - ESP_ERR_INVALID_STATE  Service is stopping or session is not open/closing/deleted
 *       - Others                 Error from claw_agent_session_interrupt()
 */
esp_err_t agent_host_session_interrupt(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                       uint32_t id);

/**
 * @brief Request hard cancellation of foreground and background work in a session
 *
 * @param[in] handle  Agent host handle
 * @param[in] ctx     Trusted execution context
 * @param[in] id      Non-zero open session identifier
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, ctx, or id is invalid
 *       - ESP_ERR_NOT_ALLOWED    Caller is not authorized for this session
 *       - ESP_ERR_INVALID_STATE  Service is stopping or session is not open/closing/deleted
 *       - Others                 Error from claw_agent_session_cancel()
 */
esp_err_t agent_host_session_cancel(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                    uint32_t id);

/**
 * @brief Close an open session stream
 *
 * @param[in] handle  Agent host handle
 * @param[in] ctx     Trusted execution context
 * @param[in] id      Non-zero open session identifier
 *
 * @return
 *       - ESP_OK                 Close requested
 *       - ESP_ERR_INVALID_ARG    handle, ctx, or id is invalid
 *       - ESP_ERR_NOT_ALLOWED    Caller is not authorized for this session
 *       - ESP_ERR_INVALID_STATE  Service is stopping or session is not open/closing/deleted
 *       - Others                 Error from claw_agent_session_close()
 */
esp_err_t agent_host_session_close(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                   uint32_t id);

/**
 * @brief Delete a live session and emit AGENT_HOST_DELETED
 *
 * @param[in] handle  Agent host handle
 * @param[in] ctx     Trusted execution context
 * @param[in] id      Non-zero session identifier
 *
 * @return
 *       - ESP_OK                 Session deleted
 *       - ESP_ERR_INVALID_ARG    handle, ctx, or id is invalid
 *       - ESP_ERR_NOT_ALLOWED    Caller is not authorized for this session
 *       - ESP_ERR_INVALID_STATE  Service is stopping or session is already deleted
 *       - Others                 Error from claw_agent_session_delete()
 */
esp_err_t agent_host_session_delete(agent_host_handle_t handle, const claw_execution_context_t *ctx,
                                    uint32_t id);

/**
 * @brief Synchronously look up the reply route of an active or recently observed turn
 *
 *        Host-only lookup for actual tool execution; never substitutes a recent unrelated chat.
 *
 * @param[in]  handle   Agent host handle
 * @param[in]  id       Non-zero session identifier
 * @param[in]  turn_id  Non-zero turn identifier
 * @param[out] out      Copied reply route on ESP_OK
 *
 * @return
 *       - ESP_OK                Route found and copied to out
 *       - ESP_ERR_INVALID_ARG   handle, id, turn_id, or out is invalid
 *       - ESP_ERR_NOT_FOUND     Session is closed/stopping/unknown or turn has no retained route
 *       - ESP_ERR_NOT_FINISHED  turn_id has not yet been observed by the stream worker
 */
esp_err_t agent_host_get_route(agent_host_handle_t handle, uint32_t id, uint32_t turn_id,
                               agent_host_reply_route_t *out);

/**
 * @brief Completion callback type for agent_host_resolve_route()
 */
typedef claw_agent_tool_route_cb_t claw_agent_route_cb_t;

/**
 * @brief Resolve a turn's reply route without blocking the Rust cooperative executor
 *
 *        On ESP_OK, callback ownership is transferred and callback runs exactly once (possibly
 *        inline during this call). On any other return, user_ctx is not consumed. Route pointers
 *        passed to callback are borrowed only during the callback. Up to 32 resolutions may be
 *        pending concurrently; a newly starting turn waits up to 2 seconds to be observed. Unknown,
 *        past, or closed turns fail rather than substituting a recent chat.
 *
 * @param[in] handle      Agent host handle
 * @param[in] session_id  Non-zero session identifier
 * @param[in] turn_id     Non-zero turn identifier
 * @param[in] callback    Completion callback
 * @param[in] user_ctx    Opaque context passed to callback
 *
 * @return
 *       - ESP_OK                Resolution accepted; callback will be invoked once
 *       - ESP_ERR_INVALID_ARG   handle, session_id, turn_id, or callback is invalid
 *       - ESP_ERR_NOT_FINISHED  Service mutex is busy; retry asynchronously
 *       - ESP_ERR_NO_MEM        Out of memory or 32 pending resolutions reached
 */
esp_err_t agent_host_resolve_route(agent_host_handle_t handle, uint32_t session_id, uint32_t turn_id,
                                   claw_agent_route_cb_t callback, void *user_ctx);

#ifdef __cplusplus
}
#endif
