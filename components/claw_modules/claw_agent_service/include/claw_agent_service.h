// Application-owned session control and the sole consumer of its Rust streams.
#pragma once
#include "claw_agent.h"
#include "claw_execution_context.h"

typedef struct claw_agent_service_t *claw_agent_service_handle_t;
typedef claw_agent_tool_route_t claw_agent_reply_route_t;

typedef enum {
    CLAW_AGENT_SERVICE_STREAM,
    CLAW_AGENT_SERVICE_RESPONDED,
    CLAW_AGENT_SERVICE_DELETED,
} claw_agent_service_event_kind_t;
typedef struct {
    claw_agent_service_event_kind_t kind;
    uint32_t session_id;
    uint32_t turn_id;
    uint32_t request_id;
    const claw_agent_event_t *event;
    const claw_agent_reply_route_t *route;
    const char *text; // Complete output at OUTPUT_END, otherwise NULL.
} claw_agent_service_event_t;
// Synchronous, borrowed event data; called without service locks. Keep bounded.
// May use session APIs, but may not stop/delete this service from the callback.
typedef esp_err_t (*claw_agent_service_event_cb_t)(const claw_agent_service_event_t *event, void *user_ctx);
typedef struct {
    claw_agent_service_event_cb_t on_event;
    void *user_ctx;
    size_t max_sessions;       // Tracked ownership records, default 128, maximum 512.
    size_t max_streams;        // Default 32, at most max_sessions.
    size_t max_pending_inputs; // Per stream, default 32, maximum 128.
    size_t max_output_bytes;   // Per stream, default 32 KiB, maximum 256 KiB.
} claw_agent_service_config_t;

// Rust AgentSystem is borrowed, initialized/started/stopped/deinitialized by host.
// Create may precede Rust init; no session calls until Rust start.
esp_err_t claw_agent_service_create(const claw_agent_service_config_t *config, claw_agent_service_handle_t *out);
// Stops accepting calls, closes and drains owned streams. Timeout retains handle.
// Quiesce external callers first. Stop is terminal; delete after success.
esp_err_t claw_agent_service_stop(claw_agent_service_handle_t handle, uint32_t timeout_ms);
esp_err_t claw_agent_service_delete(claw_agent_service_handle_t handle);
esp_err_t claw_agent_service_session_create(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                            claw_agent_session_persistence_t persistence, uint32_t *out_id);
esp_err_t claw_agent_service_session_open(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                          uint32_t id);
esp_err_t claw_agent_service_session_list(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                          uint32_t *ids, size_t capacity, size_t *count);
// submit queues a new turn; input interrupts before submit, or responds when request_id != 0.
esp_err_t claw_agent_service_session_submit(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                            uint32_t id, const char *text);
esp_err_t claw_agent_service_session_input(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                           uint32_t id, uint32_t request_id, const char *text);
esp_err_t claw_agent_service_session_respond(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                             uint32_t id, uint32_t request_id, const char *text);
esp_err_t claw_agent_service_session_interrupt(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                               uint32_t id);
esp_err_t claw_agent_service_session_cancel(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                            uint32_t id);
esp_err_t claw_agent_service_session_close(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                           uint32_t id);
esp_err_t claw_agent_service_session_delete(claw_agent_service_handle_t handle, const claw_execution_context_t *ctx,
                                            uint32_t id);
// Host-only lookup for actual tool execution. Never substitutes the last chat.
esp_err_t claw_agent_service_get_route(claw_agent_service_handle_t handle, uint32_t id, uint32_t turn_id,
                                       claw_agent_reply_route_t *out);

// Resolve a real turn's reply route without blocking the Rust cooperative executor.
// ESP_OK transfers callback ownership: callback runs exactly once (possibly during this call).
// Other returns do not consume user_ctx. Route is borrowed only during callback.
// ESP_ERR_NOT_FINISHED means the service mutex is busy; retry asynchronously.
// At most 32 pending resolutions; unknown/past/closed turns fail, never use a recent chat.
// A newly starting turn may wait up to 2 seconds for the stream owner to observe it.
typedef claw_agent_tool_route_cb_t claw_agent_route_cb_t;
esp_err_t claw_agent_service_resolve_route(claw_agent_service_handle_t handle, uint32_t session_id, uint32_t turn_id,
                                           claw_agent_route_cb_t callback, void *user_ctx);
