/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_event.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum buffer size in bytes for a schedule ID including NUL
 */
#define CLAW_SCHEDULER_ID_LEN 64

/**
 * @brief Maximum buffer size in bytes for a cron expression including NUL
 */
#define CLAW_SCHEDULER_EXPR_LEN 64

/**
 * @brief Maximum buffer size in bytes for an emitted event type including NUL
 */
#define CLAW_SCHEDULER_EVENT_TYPE_LEN 32

/**
 * @brief Maximum buffer size in bytes for an emitted event key including NUL
 */
#define CLAW_SCHEDULER_EVENT_KEY_LEN 96

/**
 * @brief Maximum buffer size in bytes for a source channel name including NUL
 */
#define CLAW_SCHEDULER_CHANNEL_LEN 16

/**
 * @brief Maximum buffer size in bytes for a chat ID including NUL
 */
#define CLAW_SCHEDULER_CHAT_ID_LEN 96

/**
 * @brief Maximum buffer size in bytes for a content type string including NUL
 */
#define CLAW_SCHEDULER_CONTENT_TYPE_LEN 24

/**
 * @brief Maximum buffer size in bytes for a session policy name including NUL
 */
#define CLAW_SCHEDULER_SESSION_POLICY_LEN 24

/**
 * @brief Maximum buffer size in bytes for event text including NUL
 */
#define CLAW_SCHEDULER_TEXT_LEN 256

/**
 * @brief Maximum buffer size in bytes for user payload JSON including NUL
 */
#define CLAW_SCHEDULER_PAYLOAD_LEN 512

/**
 * @brief Schedule recurrence kind
 */
typedef enum {
    CLAW_SCHEDULER_ITEM_ONCE = 0,     /*!< Fire once at start_at_ms */
    CLAW_SCHEDULER_ITEM_INTERVAL = 1, /*!< Fire repeatedly every interval_ms */
    CLAW_SCHEDULER_ITEM_CRON = 2,     /*!< Fire on wall-clock times matching 5-field cron_expr */
} claw_scheduler_item_kind_t;

/**
 * @brief Runtime lifecycle status of a scheduled item
 */
typedef enum {
    CLAW_SCHEDULER_STATUS_SCHEDULED = 0, /*!< Active and waiting for next_fire_ms */
    CLAW_SCHEDULER_STATUS_PAUSED = 1,    /*!< Temporarily paused; does not fire until resumed */
    CLAW_SCHEDULER_STATUS_RUNNING = 2,   /*!< Currently publishing or awaiting routed completion */
    CLAW_SCHEDULER_STATUS_COMPLETED = 3, /*!< Finished (once fired, max_runs reached, or past end_at_ms) */
    CLAW_SCHEDULER_STATUS_ERROR = 4,     /*!< Halted after a fire, publish, or completion error */
    CLAW_SCHEDULER_STATUS_DISABLED = 5,  /*!< Disabled via item.enabled == false */
} claw_scheduler_status_t;

/**
 * @brief Persistent schedule item definition
 */
typedef struct {
    char id[CLAW_SCHEDULER_ID_LEN];                         /*!< Unique non-empty schedule ID */
    bool enabled;                                           /*!< True when schedule is enabled */
    claw_scheduler_item_kind_t kind;                        /*!< Schedule recurrence kind */
    int64_t start_at_ms;                                    /*!< Optional start epoch in ms (required > 0 for ONCE) */
    int64_t end_at_ms;                                      /*!< Optional end epoch in ms; 0 means no end limit */
    int64_t interval_ms;                                    /*!< Repeat period in ms (required > 0 for INTERVAL) */
    char cron_expr[CLAW_SCHEDULER_EXPR_LEN];                /*!< 5-field cron expression (required for CRON) */
    char event_type[CLAW_SCHEDULER_EVENT_TYPE_LEN];         /*!< Emitted event type (defaults to `"schedule"`) */
    char event_key[CLAW_SCHEDULER_EVENT_KEY_LEN];           /*!< Emitted event key stored in message_id (defaults to id) */
    char source_channel[CLAW_SCHEDULER_CHANNEL_LEN];        /*!< Source channel name (defaults to `"time"`) */
    char chat_id[CLAW_SCHEDULER_CHAT_ID_LEN];               /*!< Optional chat identifier */
    char content_type[CLAW_SCHEDULER_CONTENT_TYPE_LEN];     /*!< Emitted content type (defaults to `"trigger"`) */
    char session_policy[CLAW_SCHEDULER_SESSION_POLICY_LEN]; /*!< Session policy: trigger, chat, global, ephemeral, or nosave */
    char text[CLAW_SCHEDULER_TEXT_LEN];                     /*!< Optional event text */
    char payload_json[CLAW_SCHEDULER_PAYLOAD_LEN];          /*!< User JSON payload embedded under `user_payload` (defaults to `{}`) */
    int max_runs;                                           /*!< Maximum successful runs; 0 means unlimited */
} claw_scheduler_item_t;

/**
 * @brief Point-in-time snapshot of a schedule item and its runtime state
 */
typedef struct {
    claw_scheduler_item_t item;     /*!< Schedule definition */
    claw_scheduler_status_t status; /*!< Current runtime status */
    int64_t next_fire_ms;           /*!< Next planned fire epoch in ms, or -1 if none */
    int64_t last_fire_ms;           /*!< Last fire attempt epoch in ms, or 0 if never fired */
    int64_t last_success_ms;        /*!< Last successful completion epoch in ms, or 0 */
    int run_count;                  /*!< Total completed runs */
    int missed_count;               /*!< Number of scheduled firings skipped past tick_ms tolerance */
    esp_err_t last_error_code;      /*!< Last error code recorded for this schedule */
} claw_scheduler_snapshot_t;

/**
 * @brief Callback invoked to publish a fired schedule event
 *
 * @param[in] event  Borrowed event envelope valid only for the duration of the call
 * @param[in] ctx    Borrowed publish_ctx from claw_scheduler_config_t
 *
 * @return
 *       - ESP_OK  Event accepted for routing
 *       - Others  Publication error
 */
typedef esp_err_t (*claw_scheduler_publish_fn)(const claw_event_t *event, void *ctx);

/**
 * @brief Scheduler instance configuration
 */
typedef struct {
    const char *schedules_path;              /*!< Required writable path for schedule definitions JSON */
    const char *recovery_schedules_path;     /*!< Optional read-only seed loaded only when schedules_path is missing */
    uint32_t tick_ms;                        /*!< Worker poll interval and miss tolerance in ms (1..60000) */
    uint32_t max_items;                      /*!< Maximum schedule entries (1..CLAW_SCHEDULER_MAX_ITEMS) */
    uint32_t task_stack_size;                /*!< Worker task stack size in bytes (must be > 0) */
    UBaseType_t task_priority;               /*!< Worker task FreeRTOS priority */
    BaseType_t task_core;                    /*!< Worker task CPU core affinity (or tskNO_AFFINITY) */
    claw_scheduler_publish_fn publish_event; /*!< Required event publication callback */
    void *publish_ctx;                       /*!< Borrowed context passed to publish_event; must outlive scheduler */
    bool persist_after_fire;                 /*!< True to checkpoint runtime state to NVS after firings/completions */
    bool await_completion;                   /*!< True to keep status RUNNING after publish until complete_event() */
} claw_scheduler_config_t;

/**
 * @brief Recommended task and capacity defaults for claw_scheduler_config_t
 *
 *        Paths, publish callback, and completion policy must still be set explicitly.
 */
#define CLAW_SCHEDULER_DEFAULT_CONFIG()                                                                                \
    {                                                                                                                  \
        .tick_ms = 1000, .max_items = 32, .task_stack_size = 6144, .task_priority = 5, .task_core = tskNO_AFFINITY,    \
    }

/**
 * @brief Persistent time-based event scheduler handle
 *
 *        Host must serialize lifecycle calls (create/start/stop/delete). Callbacks and their
 *        context must outlive the scheduler instance.
 */
typedef struct claw_scheduler_t *claw_scheduler_handle_t;

/**
 * @brief Hard upper bound on configurable max_items
 */
#define CLAW_SCHEDULER_MAX_ITEMS 128

/**
 * @brief Create a scheduler instance and load persisted definitions and runtime state
 *
 *        Corrupt user definitions are never silently replaced with recovery defaults.
 *
 * @param[in]  config  Scheduler configuration; paths are copied, callbacks and publish_ctx are borrowed
 * @param[out] out     Created scheduler handle, NULL on failure
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   config, out, limits, paths, or persisted JSON is invalid
 *       - ESP_ERR_INVALID_SIZE  Persisted file or entry count exceeds limits, or state path too long
 *       - ESP_ERR_NO_MEM        Out of memory
 *       - ESP_FAIL              Filesystem I/O error or cron computation failure
 *       - Others                Error from NVS state load
 */
esp_err_t claw_scheduler_create(const claw_scheduler_config_t *config, claw_scheduler_handle_t *out);

/**
 * @brief Delete a stopped scheduler instance and release its resources
 *
 * @note Host must stop the scheduler and quiesce all concurrent API callers before calling delete.
 *
 * @param[in] handle  Scheduler handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  handle is NULL, still started, or worker task is still running
 */
esp_err_t claw_scheduler_delete(claw_scheduler_handle_t handle);

/**
 * @brief Start the scheduler worker task
 *
 *        Idempotent if already running and not stopping.
 *
 * @param[in] handle  Scheduler handle
 *
 * @return
 *       - ESP_OK                 On success, or already started
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Scheduler is currently stopping
 *       - ESP_ERR_NO_MEM         Failed to create worker task
 */
esp_err_t claw_scheduler_start(claw_scheduler_handle_t handle);

/**
 * @brief Stop the scheduler worker task and wait for it to exit
 *
 * @param[in] handle   Scheduler handle
 * @param[in] wait_ms  Maximum time to wait for worker exit, in milliseconds
 *
 * @return
 *       - ESP_OK               Worker task exited
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_ERR_TIMEOUT      Worker task did not exit within wait_ms
 */
esp_err_t claw_scheduler_stop(claw_scheduler_handle_t handle, uint32_t wait_ms);

/**
 * @brief Reload schedule definitions and persisted runtime state from storage
 *
 *        Rejected if any schedule is currently publishing or awaiting completion.
 *
 * @param[in] handle  Scheduler handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL or persisted JSON is invalid
 *       - ESP_ERR_INVALID_SIZE   Persisted file or entry count exceeds limits
 *       - ESP_ERR_INVALID_STATE  An item is currently publishing or awaiting completion
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Filesystem I/O error or cron computation failure
 *       - Others                 Error from NVS state load
 */
esp_err_t claw_scheduler_reload(claw_scheduler_handle_t handle);

/**
 * @brief Add a new schedule item and persist definitions to storage
 *
 *        Applies field defaults and validates the item before persisting.
 *
 * @param[in] handle  Scheduler handle
 * @param[in] item    Schedule item definition with unique ID
 *
 * @return
 *       - ESP_OK                 Item added and persisted
 *       - ESP_ERR_INVALID_ARG    handle or item is NULL, or item validation failed
 *       - ESP_ERR_INVALID_SIZE   Unterminated string field or serialized file exceeds limit
 *       - ESP_ERR_INVALID_STATE  A schedule with item->id already exists
 *       - ESP_ERR_NO_MEM         Out of memory or schedule table is full
 *       - ESP_FAIL               Cron computation or filesystem persistence failed
 */
esp_err_t claw_scheduler_add(claw_scheduler_handle_t handle, const claw_scheduler_item_t *item);

/**
 * @brief Update an existing schedule item and persist definitions to storage
 *
 * @param[in] handle  Scheduler handle
 * @param[in] item    Updated schedule item matched by item->id
 *
 * @return
 *       - ESP_OK                 Item updated and persisted
 *       - ESP_ERR_INVALID_ARG    handle or item is NULL, or item validation failed
 *       - ESP_ERR_INVALID_SIZE   Unterminated string field or serialized file exceeds limit
 *       - ESP_ERR_INVALID_STATE  Item is currently publishing or awaiting completion
 *       - ESP_ERR_NOT_FOUND      No schedule matches item->id
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Cron computation or filesystem persistence failed
 */
esp_err_t claw_scheduler_update(claw_scheduler_handle_t handle, const claw_scheduler_item_t *item);

/**
 * @brief Remove a schedule item by ID and persist definitions to storage
 *
 * @param[in] handle  Scheduler handle
 * @param[in] id      Non-empty schedule ID
 *
 * @return
 *       - ESP_OK                 Item removed and persisted
 *       - ESP_ERR_INVALID_ARG    handle or id is NULL or empty
 *       - ESP_ERR_INVALID_SIZE   Serialized definitions exceed limit
 *       - ESP_ERR_INVALID_STATE  Item is currently publishing or awaiting completion
 *       - ESP_ERR_NOT_FOUND      No schedule matches id
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Filesystem persistence failed
 */
esp_err_t claw_scheduler_remove(claw_scheduler_handle_t handle, const char *id);

/**
 * @brief Enable or disable a schedule item and persist definitions to storage
 *
 * @param[in] handle   Scheduler handle
 * @param[in] id       Non-empty schedule ID
 * @param[in] enabled  True to enable, false to disable
 *
 * @return
 *       - ESP_OK                 State updated and persisted
 *       - ESP_ERR_INVALID_ARG    handle or id is NULL or empty
 *       - ESP_ERR_INVALID_SIZE   Serialized definitions exceed limit
 *       - ESP_ERR_INVALID_STATE  Item is currently publishing or awaiting completion
 *       - ESP_ERR_NOT_FOUND      No schedule matches id
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Cron computation or filesystem persistence failed
 */
esp_err_t claw_scheduler_enable(claw_scheduler_handle_t handle, const char *id, bool enabled);

/**
 * @brief Pause a schedule item and persist runtime state to NVS
 *
 * @param[in] handle  Scheduler handle
 * @param[in] id      Non-empty schedule ID
 *
 * @return
 *       - ESP_OK                 Item paused and state saved
 *       - ESP_ERR_INVALID_ARG    handle or id is NULL or empty
 *       - ESP_ERR_INVALID_STATE  Item is currently publishing or awaiting completion
 *       - ESP_ERR_NOT_FOUND      No schedule matches id
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from NVS state persistence
 */
esp_err_t claw_scheduler_pause(claw_scheduler_handle_t handle, const char *id);

/**
 * @brief Resume a paused or errored schedule item and persist runtime state to NVS
 *
 * @param[in] handle  Scheduler handle
 * @param[in] id      Non-empty schedule ID
 *
 * @return
 *       - ESP_OK                 Item resumed and state saved
 *       - ESP_ERR_INVALID_ARG    handle or id is NULL or empty
 *       - ESP_ERR_INVALID_STATE  Item is currently publishing or awaiting completion
 *       - ESP_ERR_NOT_FOUND      No schedule matches id
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Cron next-fire computation failed
 *       - Others                 Error from NVS state persistence
 */
esp_err_t claw_scheduler_resume(claw_scheduler_handle_t handle, const char *id);

/**
 * @brief Report routed action completion for a pending scheduled event
 *
 *        Reports route/action completion from the host result bridge (not an Agent turn or
 *        remote delivery). Supports inline completion invoked during publish_event().
 *        Duplicate or unknown event IDs return ESP_ERR_NOT_FOUND.
 *
 * @param[in] handle    Scheduler handle
 * @param[in] event_id  Non-empty event ID generated when the schedule fired
 * @param[in] result    Routing outcome (ESP_OK for success, or failure code)
 *
 * @return
 *       - ESP_OK               Completion recorded
 *       - ESP_ERR_INVALID_ARG  handle or event_id is NULL or empty
 *       - ESP_ERR_NOT_FOUND    Unknown or duplicate event_id
 *       - ESP_ERR_NO_MEM       Out of memory persisting state
 *       - Others               Error from NVS state persistence when persist_after_fire is enabled
 */
esp_err_t claw_scheduler_complete_event(claw_scheduler_handle_t handle, const char *event_id, esp_err_t result);

/**
 * @brief Immediately fire a schedule item regardless of its next_fire_ms
 *
 * @param[in] handle  Scheduler handle
 * @param[in] id      Non-empty schedule ID
 *
 * @return
 *       - ESP_OK                 Event published (when await_completion is true, check snapshot for final outcome)
 *       - ESP_ERR_INVALID_ARG    handle or id is NULL or empty
 *       - ESP_ERR_INVALID_SIZE   Rendered event payload exceeds limit
 *       - ESP_ERR_INVALID_STATE  Item already publishing/pending, scheduler stopping, or run_count saturated
 *       - ESP_ERR_NOT_FOUND      No schedule matches id
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Pre-fire state checkpoint failed
 *       - Others                 Error returned by publish_event()
 */
esp_err_t claw_scheduler_trigger_now(claw_scheduler_handle_t handle, const char *id);

/**
 * @brief Copy a single schedule's definition and runtime snapshot
 *
 * @param[in]  handle  Scheduler handle
 * @param[in]  id      Schedule ID
 * @param[out] out     Destination snapshot struct
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, id, or out is NULL
 *       - ESP_ERR_NOT_FOUND    No schedule matches id
 */
esp_err_t claw_scheduler_get_snapshot(claw_scheduler_handle_t handle, const char *id, claw_scheduler_snapshot_t *out);

/**
 * @brief Copy snapshots for all active schedule items into a caller-supplied array
 *
 *        When capacity is smaller than the active count, *count is still set to the required
 *        number of entries and ESP_ERR_INVALID_SIZE is returned without writing items.
 *
 * @param[in]  handle    Scheduler handle
 * @param[out] items     Destination snapshot array; may be NULL only when capacity is 0
 * @param[in]  capacity  Number of entries available in items
 * @param[out] count     Total number of occupied schedule entries
 *
 * @return
 *       - ESP_OK                All snapshots written
 *       - ESP_ERR_INVALID_ARG   handle or count is NULL, or items is NULL with non-zero capacity
 *       - ESP_ERR_INVALID_SIZE  capacity is less than *count
 */
esp_err_t claw_scheduler_list(claw_scheduler_handle_t handle, claw_scheduler_snapshot_t *items, size_t capacity, size_t *count);

/**
 * @brief Serialize all schedule items and their runtime state as a JSON array
 *
 *        Caller owns *out_json and must release it with free().
 *
 * @param[in]  handle    Scheduler handle
 * @param[out] out_json  Allocated JSON string, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out_json is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_scheduler_list_json(claw_scheduler_handle_t handle, char **out_json);

/**
 * @brief Serialize a single schedule item and its runtime state as a JSON object
 *
 *        Caller owns *out_json and must release it with free().
 *
 * @param[in]  handle    Scheduler handle
 * @param[in]  id        Schedule ID; NULL serializes all items as a JSON array
 * @param[out] out_json  Allocated JSON string, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out_json is NULL
 *       - ESP_ERR_NOT_FOUND    No schedule matches id
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_scheduler_get_state_json(claw_scheduler_handle_t handle, const char *id, char **out_json);

/**
 * @brief Parse, normalize defaults, and validate a schedule item from a JSON object string
 *
 * @param[in]  json  JSON object string describing a schedule item
 * @param[out] item  Populated and validated schedule item
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   json or item is NULL, malformed JSON, unknown/duplicate fields, or invalid values
 *       - ESP_ERR_INVALID_SIZE  One or more string fields exceed their fixed buffer capacity
 *       - ESP_ERR_NO_MEM        Out of memory serializing structured payload_json
 */
esp_err_t claw_scheduler_parse_item_json_string(const char *json, claw_scheduler_item_t *item);

/**
 * @brief Mark wall-clock time valid, rebase all pending schedules, and wake the worker
 *
 * @param[in] handle  Scheduler handle
 *
 * @return
 *       - ESP_OK               All schedules rebased
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_FAIL             One or more schedules failed to compute next_fire_ms
 */
esp_err_t claw_scheduler_handle_time_sync(claw_scheduler_handle_t handle);

#ifdef __cplusplus
}
#endif
