/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum byte length of a tool result summary preview, excluding NUL
 */
#define CLAW_AGENT_TOOL_RESULT_PREVIEW_BYTES 192

/**
 * @brief Maximum byte capacity of a route channel buffer, including NUL
 */
#define CLAW_AGENT_CHANNEL_BYTES 16

/**
 * @brief Maximum byte capacity of a route chat or correlation buffer, including NUL
 */
#define CLAW_AGENT_ROUTE_BYTES 96

/**
 * @brief Reply route attached to a tool invocation
 */
typedef struct {
    char channel[CLAW_AGENT_CHANNEL_BYTES];        /*!< NUL-terminated UTF-8 channel name */
    char chat_id[CLAW_AGENT_ROUTE_BYTES];          /*!< NUL-terminated UTF-8 chat identifier */
    char correlation_id[CLAW_AGENT_ROUTE_BYTES];   /*!< NUL-terminated UTF-8 correlation identifier */
    uint64_t request_id;                           /*!< Request identifier associated with the route */
    bool disable_tool_yield;                       /*!< True when the caller consumes only this turn and cannot receive detached follow-ups */
} claw_agent_tool_route_t;

/**
 * @brief Completion callback for asynchronous tool route resolution
 *
 * @param[in] result    ESP_OK on success, or error code if resolution failed
 * @param[in] route     Resolved route, borrowed for the duration of the callback; NULL on error
 * @param[in] user_ctx  Caller context supplied to the route resolver
 */
typedef void (*claw_agent_tool_route_cb_t)(esp_err_t result, const claw_agent_tool_route_t *route, void *user_ctx);

/**
 * @brief Host callback that resolves a turn's reply route without blocking the Agent executor
 *
 * @note Returning ESP_OK transfers callback ownership; the host must invoke callback exactly once
 *       (possibly inline). Returning any other error must not invoke callback. Admission must not
 *       block the Agent executor; admission and completion share a 2-second host deadline.
 *
 * @param[in] ctx           Host context from claw_agent_config_t::tool_route_ctx
 * @param[in] session_id    Numeric session identifier
 * @param[in] turn_id       Numeric turn identifier
 * @param[in] callback      Completion callback to invoke when route resolution finishes
 * @param[in] callback_ctx  Opaque context to pass to callback
 *
 * @return
 *       - ESP_OK                Resolution accepted; callback will be invoked once
 *       - ESP_ERR_NOT_FINISHED  Host is busy; Agent retries asynchronously within the 2-second deadline
 *       - Others                Terminal resolution failure
 */
typedef esp_err_t (*claw_agent_resolve_route_fn_t)(void *ctx, uint32_t session_id, uint32_t turn_id,
                                                   claw_agent_tool_route_cb_t callback, void *callback_ctx);

struct claw_lua_runtime_t;

/**
 * @brief Configuration for initializing the Rust Agent runtime
 */
typedef struct {
    const char *api_key;                            /*!< Initial root API key (UTF-8); all four initial API fields may be
                                                         NULL/empty to start unbound and call claw_agent_link_api() later */
    const char *backend_type;                       /*!< Initial root API backend type (UTF-8), e.g. "openai_compatible" */
    const char *model;                              /*!< Initial root API model name (UTF-8) */
    const char *base_url;                           /*!< Initial root API base URL (UTF-8) */
    const char *persistence_dir;                    /*!< Required non-NULL UTF-8 persistence root directory */
    const char *skills_root_dir;                    /*!< Optional writable DATA skills root, e.g. "<DATA>/skills";
                                                         scanned before system_skills_root_dir */
    const char *system_skills_root_dir;             /*!< Optional read-only firmware skills root, e.g. "/system/skills";
                                                         scanned after skills_root_dir */
    const char *data_root_dir;                      /*!< Optional writable DATA root that users call the data
                                                         directory; named in the Lua tool descriptions and path errors */
    struct claw_lua_runtime_t *lua_runtime;         /*!< Required borrowed Lua runtime; must outlive Agent deinit and
                                                         pending callbacks. Stop Agent before stopping Lua runtime */
    claw_agent_resolve_route_fn_t resolve_tool_route; /*!< Required host callback for asynchronous tool route resolution */
    void *tool_route_ctx;                           /*!< Required borrowed context passed to resolve_tool_route; must
                                                         outlive Agent deinit and pending route callbacks */
    uint32_t lua_exec_yield_ms;                     /*!< Default foreground wait for lua_exec before yielding a running job ID;
                                                         0 disables automatic background yield and waits for completion */
} claw_agent_config_t;

/**
 * @brief LLM API configuration linked to an agent purpose
 */
typedef struct {
    const char *api_key;          /*!< UTF-8 API credential (required unless auth_type is "none") */
    const char *backend_type;     /*!< Required non-NULL UTF-8 backend type, e.g. "openai_compatible" */
    const char *model;            /*!< Required non-NULL UTF-8 model name */
    const char *base_url;         /*!< Required non-NULL UTF-8 endpoint base URL */
    const char *auth_type;        /*!< Optional auth mode ("bearer", "api-key", "none"); NULL/empty uses backend default */
    const char *max_tokens_field; /*!< Optional JSON field name for max tokens; NULL uses backend default */
    const char *reasoning_effort; /*!< Optional reasoning effort level; NULL uses backend default */
    uint32_t timeout_ms;          /*!< Request timeout in milliseconds; 0 preserves backend default */
    uint32_t max_tokens;          /*!< Maximum output tokens; 0 preserves backend default */
    size_t image_max_bytes;       /*!< Maximum inline image size in bytes; 0 preserves backend default */
    bool image_remote_url_only;   /*!< When true, disallow inline image payloads and allow remote URLs only */
    bool trace_header;            /*!< When true, send each request's origin as "x-claw-trace: purpose=...[;session=..;agent=..;turn=..;iteration=..]" */
} claw_agent_api_config_t;

/**
 * @brief Target purpose for an LLM API binding
 */
typedef enum {
    CLAW_AGENT_API_PURPOSE_ROOT_AGENT = 0, /*!< Primary root agent loop */
    CLAW_AGENT_API_PURPOSE_SUBAGENT = 1,   /*!< Subagent execution */
    CLAW_AGENT_API_PURPOSE_MEMORY = 2,     /*!< Memory extraction and management */
    CLAW_AGENT_API_PURPOSE_COMPACTION = 3, /*!< Context compaction */
} claw_agent_api_purpose_t;

/**
 * @brief Session persistence policy
 */
typedef enum {
    CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT = 0, /*!< Checkpointed to storage; survives runtime restarts */
    CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL = 1,  /*!< In-memory only for the current process */
} claw_agent_session_persistence_t;

/**
 * @brief Event kinds delivered by claw_agent_session_receive()
 */
typedef enum {
    CLAW_AGENT_EVENT_KIND_TURN_STARTED = 0,      /*!< Turn started; payload in data.turn_started */
    CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED = 1,   /*!< Turn requires external input; payload in data.input_requested */
    CLAW_AGENT_EVENT_KIND_ITERATION_STARTED = 2, /*!< Model iteration started; payload in data.iteration */
    CLAW_AGENT_EVENT_KIND_REASONING_DELTA = 3,   /*!< Reasoning text fragment; payload in data.text_delta */
    CLAW_AGENT_EVENT_KIND_REASONING_END = 4,     /*!< End of reasoning stream; no payload */
    CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA = 5,      /*!< Assistant output fragment; payload in data.text_delta */
    CLAW_AGENT_EVENT_KIND_OUTPUT_END = 6,        /*!< End of assistant output stream; no payload */
    CLAW_AGENT_EVENT_KIND_TOOL_RESULT = 7,       /*!< One tool result with metadata, ok/background state and bounded
                                                      summary in data.tool_result; accepted background work is not yet completed */
    CLAW_AGENT_EVENT_KIND_TOOL_CALLS_END = 8,    /*!< End of tool call batch; no payload */
    CLAW_AGENT_EVENT_KIND_ITERATION_ENDED = 9,   /*!< Model iteration ended; no payload */
    CLAW_AGENT_EVENT_KIND_TURN_ENDED = 10,       /*!< Turn ended; payload in data.turn_ended */
    CLAW_AGENT_EVENT_KIND_ERROR = 11,            /*!< Error event; payload in data.error */
    CLAW_AGENT_EVENT_KIND_CLOSED = 12,           /*!< Session stream closed (terminal); no payload */
    CLAW_AGENT_EVENT_KIND_USAGE = 13,            /*!< Token usage counters in data.usage; emitted only when claw-cabi is built with cache_profile */
    CLAW_AGENT_EVENT_KIND_TOOL_STARTED = 14,     /*!< Authorized tool dispatch before polling the handler; payload in data.tool_call */
    CLAW_AGENT_EVENT_KIND_CANCELLED = 15,        /*!< Turn execution cancelled (TURN_ENDED follows); no payload */
    CLAW_AGENT_EVENT_KIND_INPUT_WITHDRAWN = 17,  /*!< Pending operation expired, payload in data.withdrawn_request_id */
    CLAW_AGENT_EVENT_KIND_INTERRUPTED = 16,      /*!< Turn execution interrupted (TURN_ENDED follows); no payload */
} claw_agent_event_kind_t;

/**
 * @brief Origin of a session turn
 */
typedef enum {
    CLAW_AGENT_TURN_ORIGIN_USER = 0,      /*!< User-submitted turn */
    CLAW_AGENT_TURN_ORIGIN_TOOL_CALL = 1, /*!< Turn originated by a detached tool completion */
} claw_agent_turn_origin_t;

/**
 * @brief Kind of interactive input requested by a turn
 */
typedef enum {
    CLAW_AGENT_INPUT_REQUEST_KIND_OPERATION_APPROVAL = 1, /*!< One operation inside a running tool */
    CLAW_AGENT_INPUT_REQUEST_KIND_PERMISSION_APPROVAL = 0, /*!< Permission approval for a pending tool call */
} claw_agent_input_request_kind_t;

/**
 * @brief Payload for CLAW_AGENT_EVENT_KIND_TURN_STARTED
 */
typedef struct {
    uint32_t turn_id;                /*!< Numeric turn identifier */
    claw_agent_turn_origin_t origin; /*!< Turn origin */
    uint32_t source_turn_id;         /*!< Dispatching turn id for a detached completion; 0 if unknown or user turn */
} claw_agent_turn_started_event_t;

/**
 * @brief Tool call metadata payload
 */
typedef struct {
    char *id;             /*!< Owned UTF-8 tool call identifier */
    char *name;           /*!< Owned UTF-8 tool name */
    char *arguments_json; /*!< Owned UTF-8 JSON arguments string */
} claw_agent_tool_call_event_t;

/**
 * @brief Payload for CLAW_AGENT_EVENT_KIND_TOOL_RESULT
 */
typedef struct {
    claw_agent_tool_call_event_t call; /*!< Tool call metadata */
    bool ok;                           /*!< true if the tool succeeded */
    bool background;                   /*!< true if accepted for background execution and not completed yet */
    const char *summary;               /*!< Owned UTF-8 result preview, at most 192 bytes */
} claw_agent_tool_result_event_t;

/**
 * @brief Payload for CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED
 */
typedef struct {
    uint32_t request_id;                    /*!< Non-zero request identifier to pass to claw_agent_session_respond() */
    claw_agent_input_request_kind_t kind;   /*!< Kind of input requested */
    claw_agent_tool_call_event_t tool_call; /*!< Tool call awaiting approval */
    char *reason;                           /*!< Owned UTF-8 reason supplied by the permission policy */
} claw_agent_input_requested_event_t;

/**
 * @brief Payload for CLAW_AGENT_EVENT_KIND_ITERATION_STARTED
 */
typedef struct {
    uint32_t iteration_id; /*!< Numeric iteration identifier */
} claw_agent_iteration_event_t;

/**
 * @brief Payload for CLAW_AGENT_EVENT_KIND_REASONING_DELTA and CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA
 */
typedef struct {
    char *text; /*!< Owned UTF-8 append fragment */
} claw_agent_text_delta_event_t;

/**
 * @brief Payload for CLAW_AGENT_EVENT_KIND_TURN_ENDED
 */
typedef struct {
    uint32_t turn_id; /*!< Numeric identifier of the ended turn */
} claw_agent_turn_ended_event_t;

/**
 * @brief Payload for CLAW_AGENT_EVENT_KIND_ERROR
 */
typedef struct {
    char *message; /*!< Owned UTF-8 error message */
} claw_agent_error_event_t;

/**
 * @brief Payload for CLAW_AGENT_EVENT_KIND_USAGE
 *
 *        UINT64_MAX in any counter indicates that the provider did not report it.
 */
typedef struct {
    uint64_t input_tokens;       /*!< Prompt input token count, or UINT64_MAX if unreported */
    uint64_t output_tokens;      /*!< Generated output token count, or UINT64_MAX if unreported */
    uint64_t cache_read_tokens;  /*!< Cache-hit input token count, or UINT64_MAX if unreported */
    uint64_t cache_write_tokens; /*!< Cache-write input token count, or UINT64_MAX if unreported */
} claw_agent_usage_event_t;

/**
 * @brief Tagged payload union for claw_agent_event_t
 */
typedef union {
    claw_agent_turn_started_event_t turn_started;       /*!< Active for TURN_STARTED */
    claw_agent_input_requested_event_t input_requested; /*!< Active for INPUT_REQUESTED */
    claw_agent_iteration_event_t iteration;             /*!< Active for ITERATION_STARTED (ITERATION_ENDED has no payload) */
    claw_agent_text_delta_event_t text_delta;           /*!< Active for REASONING_DELTA and OUTPUT_DELTA */
    claw_agent_tool_call_event_t tool_call;             /*!< Active for TOOL_STARTED */
    claw_agent_tool_result_event_t tool_result;         /*!< Active for TOOL_RESULT */
    claw_agent_turn_ended_event_t turn_ended;           /*!< Active for TURN_ENDED */
    claw_agent_error_event_t error;                     /*!< Active for ERROR */
    claw_agent_usage_event_t usage;                     /*!< Active for USAGE */
    uint32_t withdrawn_request_id;                      /*!< Active for INPUT_WITHDRAWN */
    uint32_t reserved;                                  /*!< Placeholder for events with no payload */
} claw_agent_event_data_t;

/**
 * @brief Event received from an open session stream
 */
typedef struct {
    claw_agent_event_kind_t kind; /*!< Discriminator selecting the active member of data */
    claw_agent_event_data_t data; /*!< Event payload; owned strings remain valid until claw_agent_event_free() */
} claw_agent_event_t;

/**
 * @brief Construct the agent runtime in the stopped state
 *
 *        Creates and retains AgentSystem, restores persistent state, and registers capability tools.
 *        If all four initial API fields are configured, links them as the default ROOT_AGENT API. If
 *        all four are NULL/empty, starts unbound for later configuration via claw_agent_link_api().
 *        Session operations remain disabled until claw_agent_start().
 *
 * @param[in] config  Runtime configuration; strings are copied during this call
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config is NULL, initial API is partially configured, a required string is invalid,
 *                                or backend_type is unknown
 *       - ESP_ERR_INVALID_STATE  Runtime is already initialized
 *       - ESP_FAIL               Lua host setup, bootstrap worker, or AgentSystem construction failed
 */
esp_err_t claw_agent_init(const claw_agent_config_t *config);

/**
 * @brief Link or replace an LLM API configuration for one purpose
 *
 *        May be called before or after claw_agent_start(). A running agent observes changes at the
 *        next turn boundary without disturbing an in-flight turn. Bindings survive stop/start cycles
 *        and are released only by claw_agent_deinit().
 *
 * @param[in] config      API configuration; strings are copied during this call
 * @param[in] purpose     Purpose to bind
 * @param[in] is_default  If true, also use this configuration as fallback for unbound purposes
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config, purpose, or auth_type is invalid, or a required string is missing/non-UTF-8/empty
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized
 *       - ESP_FAIL               Unexpected backend binding failure
 */
esp_err_t claw_agent_link_api(const claw_agent_api_config_t *config,
                              claw_agent_api_purpose_t purpose,
                              bool is_default);

/**
 * @brief Transition an initialized runtime from stopped to running
 *
 *        Activates the registered tool set and enables session operations while retaining the
 *        AgentSystem created by claw_agent_init().
 *
 * @return
 *       - ESP_OK                 On success, or already started
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized
 *       - ESP_FAIL               Tool activation failed
 */
esp_err_t claw_agent_start(void);

/**
 * @brief Transition a running runtime back to the initialized/stopped state
 *
 *        Deactivates the registered tool set and disables session operations while retaining
 *        AgentSystem, API bindings, session state, and open session connections.
 *
 * @return
 *       - ESP_OK                 On success, or initialized and not running
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized
 *       - ESP_FAIL               Tool deactivation failed
 */
esp_err_t claw_agent_stop(void);

/**
 * @brief Stop if needed and release the runtime and its AgentSystem
 *
 *        Destroys API bindings, in-memory sessions, open streams, and the orchestrator worker.
 *
 * @return
 *       - ESP_OK    On success, or already deinitialized
 *       - ESP_FAIL  Tool deactivation failed (runtime state is still released)
 */
esp_err_t claw_agent_deinit(void);

/**
 * @brief Nonblockingly read the number of currently active child subagents
 *
 *        Writes 0 when the runtime is uninitialized or stopped.
 *
 * @param[out] out_count  Active subagent count written on ESP_OK
 *
 * @return
 *       - ESP_OK                Count written to out_count
 *       - ESP_ERR_INVALID_ARG   out_count is NULL
 *       - ESP_ERR_NOT_FINISHED  Runtime lock is contended; caller may retry later
 */
esp_err_t claw_agent_try_get_active_subagents(size_t *out_count);

/**
 * @brief Open a numeric session's event stream
 *
 * @param[in] session_id  Non-zero live session id returned by claw_agent_session_create()
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    session_id is 0
 *       - ESP_ERR_INVALID_STATE  Runtime is not started, worker is stopped, or session is already open
 *       - ESP_ERR_NOT_FOUND      session_id is not live
 *       - ESP_FAIL               Unexpected agent error
 */
esp_err_t claw_agent_session_open(uint32_t session_id);

/**
 * @brief Read one page of committed persistent session history without opening the event stream
 *
 * @param[in]  session_id  Non-zero persistent session id
 * @param[in]  before      Exclusive visible message cursor; 0 selects the newest page
 * @param[in]  limit       Maximum visible messages, in range 1..50
 * @param[in]  max_size    Serialized page budget in bytes, including NUL
 * @param[out] out_json    Owned NUL-terminated JSON on success, NULL on failure.
 *                         Release the unmodified string with claw_agent_history_free().
 *
 * @return
 *       - ESP_OK                 Page returned
 *       - ESP_ERR_INVALID_ARG    session_id is 0, out_json is NULL, max_size is 0, limit is outside 1..50, or session is ephemeral
 *       - ESP_ERR_INVALID_STATE  Runtime is not started or worker stopped
 *       - ESP_ERR_NOT_FOUND      session_id is not found
 *       - ESP_ERR_INVALID_SIZE   Encoded page exceeds max_size
 *       - ESP_ERR_NO_MEM         Cannot allocate page storage
 *       - ESP_FAIL               History read failed
 */
esp_err_t claw_agent_session_read_history(uint32_t session_id, size_t before, size_t limit,
                                          size_t max_size, char **out_json);

/**
 * @brief Release a history page exactly once
 * @param[in] page  Unmodified result of claw_agent_session_read_history(), or NULL
 */
void claw_agent_history_free(char *page);

/**
 * @brief Submit input text to an open session's FIFO inbox
 *
 *        Messages are appended to the session's FIFO inbox, including while another turn is active.
 *
 * @param[in] session_id  Non-zero open session id
 * @param[in] text        Non-NULL UTF-8 message string
 *
 * @return
 *       - ESP_OK                 Input accepted into the session inbox
 *       - ESP_ERR_INVALID_ARG    session_id is 0, or text is NULL or invalid UTF-8
 *       - ESP_ERR_INVALID_STATE  Runtime is not started, worker is stopped, or input was cancelled
 *       - ESP_ERR_NOT_FOUND      session_id is not open
 *       - ESP_ERR_NO_MEM         Session input capacity exhausted
 *       - ESP_FAIL               Unexpected scheduling failure
 */
esp_err_t claw_agent_session_submit(uint32_t session_id, const char *text);

/**
 * @brief Dispatch mode for claw_agent_session_input_begin()
 */
typedef enum {
    CLAW_AGENT_INPUT_APPEND = 0,    /*!< Queue without interrupting the active turn (request_id must be 0) */
    CLAW_AGENT_INPUT_INTERRUPT = 1, /*!< Interrupt active turn then queue (request_id must be 0) */
    CLAW_AGENT_INPUT_RESPOND = 2,   /*!< Answer a pending input request (request_id must be non-zero) */
} claw_agent_input_mode_t;

/**
 * @brief Begin nonblocking input admission on an open session
 *
 *        Appends, interrupts and appends, or responds to the specified input request according to
 *        mode. On ESP_OK, text is copied and an operation receipt is returned. Limited to 32
 *        outstanding receipts, 256 KiB total pending text, and 64 KiB per text.
 *
 * @note Every accepted operation must be polled to a terminal state via claw_agent_session_input_poll()
 *       and quiesced before claw_agent_deinit().
 *
 * @param[in]  session_id     Non-zero open session id
 * @param[in]  mode           Dispatch mode selecting append, interrupt, or respond semantics
 * @param[in]  request_id     Pending input request id when mode is RESPOND; must be 0 otherwise
 * @param[in]  text           Non-NULL UTF-8 text (at most 64 KiB)
 * @param[out] out_operation  Operation receipt handle; set to 0 on error
 *
 * @return
 *       - ESP_OK                 Admission started; poll out_operation to completion
 *       - ESP_ERR_INVALID_ARG    session_id is 0, mode/request_id invalid, text is NULL/non-UTF-8, or out_operation is NULL
 *       - ESP_ERR_INVALID_SIZE   text exceeds 64 KiB
 *       - ESP_ERR_INVALID_STATE  Runtime is not started, worker is stopped, or request state is invalid
 *       - ESP_ERR_NOT_FOUND      session_id is not open
 *       - ESP_ERR_NOT_FINISHED   Runtime or session lock is busy; no ownership transferred
 *       - ESP_ERR_NO_MEM         Receipt count, pending byte budget, or session input capacity exhausted
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_session_input_begin(uint32_t session_id, claw_agent_input_mode_t mode,
                                         uint32_t request_id, const char *text,
                                         uint64_t *out_operation);

/**
 * @brief Poll a nonblocking input operation for actor acceptance
 *
 *        On ESP_OK, the operation is consumed and out_result receives the actor acceptance/rejection
 *        status (not turn completion).
 *
 * @param[in]  operation   Operation receipt from claw_agent_session_input_begin()
 * @param[out] out_result  Terminal actor result, written only on ESP_OK
 *
 * @return
 *       - ESP_OK                 Operation completed and consumed; result written to out_result
 *       - ESP_ERR_INVALID_ARG    out_result is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized
 *       - ESP_ERR_NOT_FOUND      operation is unknown or already consumed
 *       - ESP_ERR_NOT_FINISHED   Runtime lock is busy or operation is still pending
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_session_input_poll(uint64_t operation, esp_err_t *out_result);

/**
 * @brief Request cancellation of a pending nonblocking input operation before actor acceptance
 *
 * @note Cancellation is advisory only before acceptance; callers must continue polling with
 *       claw_agent_session_input_poll() until a terminal result is returned.
 *
 * @param[in] operation  Operation receipt from claw_agent_session_input_begin()
 *
 * @return
 *       - ESP_OK                 Cancellation requested
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized
 *       - ESP_ERR_NOT_FOUND      operation is unknown or already consumed
 *       - ESP_ERR_NOT_FINISHED   Runtime lock is busy
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_session_input_cancel(uint64_t operation);

/**
 * @brief Respond to an INPUT_REQUESTED event inside the active turn
 *
 *        Resumes the waiting turn instead of starting a new turn.
 *
 * @param[in] session_id  Non-zero open session id
 * @param[in] request_id  Non-zero request id from the latest INPUT_REQUESTED event
 * @param[in] text        Non-NULL UTF-8 response string
 *
 * @return
 *       - ESP_OK                 Response accepted by the worker
 *       - ESP_ERR_INVALID_ARG    session_id or request_id is 0, or text is NULL/non-UTF-8
 *       - ESP_ERR_INVALID_STATE  Runtime is not running, session is not awaiting input, or request_id is stale
 *       - ESP_ERR_NOT_FOUND      session_id is not open
 *       - ESP_ERR_NO_MEM         Session input capacity exhausted
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_session_respond(uint32_t session_id,
                                     uint32_t request_id,
                                     const char *text);

/**
 * @brief Request graceful interruption of the active foreground turn
 *
 *        The stream may not emit TURN_ENDED immediately; keep receiving events.
 *
 * @param[in] session_id  Non-zero open session id
 *
 * @return
 *       - ESP_OK                 Interrupt accepted or already unnecessary
 *       - ESP_ERR_INVALID_ARG    session_id is 0
 *       - ESP_ERR_INVALID_STATE  Runtime is not started or interrupt delivery failed
 *       - ESP_ERR_NOT_FOUND      session_id is not open or stream is terminal
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_session_interrupt(uint32_t session_id);

/**
 * @brief Request hard cancellation of foreground and background work in a session
 *
 *        The stream may not emit TURN_ENDED or CLOSED immediately; keep receiving events.
 *
 * @param[in] session_id  Non-zero open session id
 *
 * @return
 *       - ESP_OK                 Cancel accepted or already unnecessary
 *       - ESP_ERR_INVALID_ARG    session_id is 0
 *       - ESP_ERR_INVALID_STATE  Runtime is not started or cancel delivery failed
 *       - ESP_ERR_NOT_FOUND      session_id is not open or stream is terminal
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_session_cancel(uint32_t session_id);

/**
 * @brief Create a new numeric session with caller-selected persistence
 *
 * @param[in]  persistence     Session persistence mode
 * @param[out] out_session_id  Created non-zero session id
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    persistence is unknown or out_session_id is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is not started
 *       - ESP_FAIL               Session creation failed
 */
esp_err_t claw_agent_session_create(claw_agent_session_persistence_t persistence,
                                    uint32_t *out_session_id);

/**
 * @brief List live numeric session ids
 *
 *        On ESP_OK or ESP_ERR_INVALID_SIZE, out_count receives the total live session count.
 *
 * @param[out] out_session_ids  Output array for session ids; may be NULL only when capacity is 0
 * @param[in]  capacity         Number of entries available in out_session_ids
 * @param[out] out_count        Total number of live sessions
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    out_count is NULL, or out_session_ids is NULL while capacity is non-zero
 *       - ESP_ERR_INVALID_STATE  Runtime is not started
 *       - ESP_ERR_INVALID_SIZE   capacity is smaller than the live session count
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_session_list(uint32_t *out_session_ids,
                                  size_t capacity,
                                  size_t *out_count);

/**
 * @brief Close an open numeric session stream
 *
 *        Cancels live work associated with the open stream and eventually yields CLOSED. The session
 *        id remains live and may be opened again.
 *
 * @param[in] session_id  Non-zero open session id
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    session_id is 0
 *       - ESP_ERR_INVALID_STATE  Runtime is not started or worker is stopped
 *       - ESP_ERR_NOT_FOUND      session_id is not open
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_session_close(uint32_t session_id);

/**
 * @brief Delete a live numeric session id
 *
 *        If the session has an open stream, cancels live work and eventually yields CLOSED.
 *
 * @param[in] session_id  Non-zero live session id
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    session_id is 0
 *       - ESP_ERR_INVALID_STATE  Runtime is not started, already deleting, or deletion failed
 *       - ESP_ERR_NOT_FOUND      session_id is not live
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_session_delete(uint32_t session_id);

/**
 * @brief Receive the next event from an open session stream
 *
 *        Consumes one event per call. TURN_ENDED closes one turn while keeping the stream open;
 *        CLOSED is terminal. When timeout_ms is 0, performs a nonblocking poll. On timeout the
 *        stream is retained for subsequent calls.
 *
 * @note On ESP_OK, release owned strings in out_event with claw_agent_event_free().
 *
 * @param[in]  session_id  Non-zero open session id
 * @param[out] out_event   Populated event on ESP_OK
 * @param[in]  timeout_ms  Maximum wait time in milliseconds; 0 polls without blocking
 *
 * @return
 *       - ESP_OK                 Event populated in out_event
 *       - ESP_ERR_INVALID_ARG    session_id is 0 or out_event is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is not started
 *       - ESP_ERR_NOT_FOUND      session_id is not open
 *       - ESP_ERR_TIMEOUT        No event arrived before timeout_ms, or stream is already terminal
 *       - ESP_FAIL               Event allocation or marshalling failed
 */
esp_err_t claw_agent_session_receive(uint32_t session_id,
                                     claw_agent_event_t *out_event,
                                     uint32_t timeout_ms);

/**
 * @brief Free owned strings inside an event returned by claw_agent_session_receive()
 *
 *        After return, the event is reset to CLAW_AGENT_EVENT_KIND_CLOSED with no owned payload.
 *
 * @param[in,out] event  Event to release; NULL is ignored
 */
void claw_agent_event_free(claw_agent_event_t *event);

/**
 * @brief Check whether a string is a valid skill identifier
 *
 * @param[in] skill_id  Candidate NUL-terminated UTF-8 skill id; NULL returns false
 *
 * @return
 *       - true   skill_id is a valid skill identifier
 *       - false  skill_id is NULL, non-UTF-8, or fails identifier rules
 */
bool claw_agent_skill_id_is_valid(const char *skill_id);

/**
 * @brief Reload the shared Rust Skill registry from configured skill roots
 *
 *        Shares lifecycle with claw_agent_init()/claw_agent_deinit().
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized
 *       - ESP_ERR_INVALID_ARG    Malformed skill package encountered
 *       - ESP_ERR_INVALID_SIZE   Skill document exceeds size limit
 *       - ESP_ERR_TIMEOUT        Another registry mutation is in progress
 *       - ESP_FAIL               Reload failed
 */
esp_err_t claw_agent_skills_reload(void);

/**
 * @brief Write the formatted list of discovered skills into a caller buffer
 *
 *        Output is bounded to 64 KiB and never truncated; no pointer is retained.
 *
 * @param[out] buffer  Output buffer for the NUL-terminated text
 * @param[in]  size    Capacity of buffer in bytes, including NUL
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    buffer is NULL or size is 0
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized
 *       - ESP_ERR_INVALID_SIZE   buffer is too small for the NUL-terminated output
 *       - ESP_ERR_TIMEOUT        Another registry mutation is in progress
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_skills_list(char *buffer, size_t size);

/**
 * @brief Write the skill catalog summary into a caller buffer
 *
 *        Output is bounded to 64 KiB and never truncated; no pointer is retained.
 *
 * @param[out] buffer  Output buffer for the NUL-terminated catalog text
 * @param[in]  size    Capacity of buffer in bytes, including NUL
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    buffer is NULL or size is 0
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized
 *       - ESP_ERR_INVALID_SIZE   buffer is too small for the NUL-terminated output
 *       - ESP_ERR_TIMEOUT        Another registry mutation is in progress
 *       - ESP_FAIL               Unexpected failure
 */
esp_err_t claw_agent_skills_catalog(char *buffer, size_t size);

/**
 * @brief Load a skill's document into a caller buffer
 *
 *        Output is bounded to 64 KiB and never truncated; no pointer is retained.
 *
 * @param[in]  skill_id  Valid NUL-terminated UTF-8 skill identifier
 * @param[out] buffer    Output buffer for the NUL-terminated skill document
 * @param[in]  size      Capacity of buffer in bytes, including NUL
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    skill_id is invalid, buffer is NULL, size is 0, or skill document is malformed
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized
 *       - ESP_ERR_NOT_FOUND      Skill not found
 *       - ESP_ERR_INVALID_SIZE   buffer is too small or document exceeds size limit
 *       - ESP_ERR_TIMEOUT        Another registry mutation is in progress
 *       - ESP_FAIL               Document read failed
 */
esp_err_t claw_agent_skill_document(const char *skill_id, char *buffer, size_t size);

/**
 * @brief Validate and publish an already staged DATA skill package
 *
 *        SYSTEM packages are read-only. No pointer is retained.
 *
 * @param[in] skill_id  Valid NUL-terminated UTF-8 skill identifier
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    skill_id is invalid or staged package is malformed
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized or target is read-only
 *       - ESP_ERR_NOT_FOUND      Staged skill package not found
 *       - ESP_ERR_INVALID_SIZE   Staged package exceeds size limit
 *       - ESP_ERR_TIMEOUT        Another registry mutation is in progress
 *       - ESP_FAIL               Publish failed
 */
esp_err_t claw_agent_skill_publish(const char *skill_id);

/**
 * @brief Remove a runtime-installed DATA skill package
 *
 *        SYSTEM packages are read-only. Removal may partially modify storage before returning an
 *        error; callers must not automatically replay mutations. No pointer is retained.
 *
 * @param[in] skill_id  Valid NUL-terminated UTF-8 skill identifier
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    skill_id is invalid
 *       - ESP_ERR_INVALID_STATE  Runtime is not initialized or skill is a read-only SYSTEM package
 *       - ESP_ERR_NOT_FOUND      Skill not found
 *       - ESP_ERR_TIMEOUT        Another registry mutation is in progress
 *       - ESP_FAIL               Removal failed
 */
esp_err_t claw_agent_skill_remove(const char *skill_id);

#ifdef __cplusplus
}
#endif
