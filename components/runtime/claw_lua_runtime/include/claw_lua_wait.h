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
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum number of wait sources accepted by a single claw_lua_wait_any() call
 */
#define CLAW_LUA_WAIT_MAX_SOURCES 32

/**
 * @brief Sentinel timeout indicating wait without a per-call timeout (bounded only by cancellation and job deadline)
 */
#define CLAW_LUA_WAIT_INFINITE UINT32_MAX

/**
 * @brief Opaque reference-counted wakeup handle bound to a Lua job
 *
 *        Backed by a dedicated binary semaphore rather than FreeRTOS task notifications so
 *        ESP-IDF drivers remain free to use task notifications. Producers that retain a waker
 *        must pair every claw_lua_waker_retain() with claw_lua_waker_release().
 */
typedef struct claw_lua_waker_t *claw_lua_waker_handle_t;

/**
 * @brief Stack-allocated waiter link passed to event source bind/unbind callbacks
 *
 *        Single-waiter sources should store only node->waker under their internal lock and must
 *        not retain a pointer to node. Multi-waiter sources may link node under their source lock
 *        and must unlink it under the same lock before unbind() returns.
 */
typedef struct claw_lua_wait_node {
    claw_lua_waker_handle_t waker;   /*!< Borrowed waker of the waiting job, set by the runtime */
    struct claw_lua_wait_node *next; /*!< Intrusive link reserved for multi-waiter sources */
} claw_lua_wait_node_t;

/**
 * @brief Operations table for a level-triggered wait source
 */
typedef struct {
    bool (*ready)(void *ctx);                              /*!< Non-blocking, non-consuming readiness probe */
    void (*bind)(void *ctx, claw_lua_wait_node_t *node);   /*!< Register waiter under source lock */
    void (*unbind)(void *ctx, claw_lua_wait_node_t *node); /*!< Unregister waiter under same lock; must not block */
    int64_t (*next_deadline_us)(void *ctx);                /*!< Optional next esp_timer_get_time() wakeup, or 0 */
} claw_lua_wait_ops_t;

/**
 * @brief Wait source instance binding a static operations table to a source context
 */
typedef struct {
    const claw_lua_wait_ops_t *ops; /*!< Static operations table (must be non-NULL) */
    void *ctx;                      /*!< Opaque source context passed to ops callbacks */
} claw_lua_wait_source_t;

/**
 * @brief Adapter exposing a Lua userdata metatable to wait.any()
 */
typedef struct {
    bool (*get_source)(lua_State *L, int index, claw_lua_wait_source_t *out); /*!< Populate *out for userdata at index */
} claw_lua_wait_adapter_t;

/**
 * @brief Outcome of a unified wait call
 */
typedef enum {
    CLAW_LUA_WAIT_READY,   /*!< At least one source became ready */
    CLAW_LUA_WAIT_TIMEOUT, /*!< Per-call timeout or deadline elapsed before any source became ready */
    CLAW_LUA_WAIT_STOPPED, /*!< Job cancellation, job deadline, or os.exit ended the wait (*_try variants only) */
} claw_lua_wait_result_t;

/**
 * @brief Intrusive exit-cleanup guard embedded in a native object owned by a Lua VM
 *
 *        Registered guards are released in reverse (LIFO) order during VM teardown before
 *        lua_close(). Zero heap allocation is required to attach or detach a guard.
 */
typedef struct claw_lua_guard {
    void (*release)(struct claw_lua_guard *guard); /*!< Invoked once during VM cleanup; hook disabled, must not raise */
    const char *kind;                              /*!< Static type label for diagnostics, e.g. "mqtt.client" */
    struct claw_lua_guard *prev;                   /*!< Previous guard in VM list (runtime internal) */
    struct claw_lua_guard *next;                   /*!< Next guard in VM list (runtime internal) */
    bool attached;                                 /*!< True while attached to a VM (runtime internal) */
} claw_lua_guard_t;

/**
 * @brief Increment the reference count of a waker handle
 *
 * @param[in] waker  Waker handle, NULL is ignored
 */
void claw_lua_waker_retain(claw_lua_waker_handle_t waker);

/**
 * @brief Decrement the reference count of a waker handle and free it when it reaches zero
 *
 * @param[in] waker  Waker handle, NULL is ignored
 */
void claw_lua_waker_release(claw_lua_waker_handle_t waker);

/**
 * @brief Signal a waker from task context
 *
 *        Wakeups are coalesced hints; the woken job re-checks source readiness and stop state.
 *
 * @param[in] waker  Waker handle, NULL is ignored
 */
void claw_lua_waker_wake(claw_lua_waker_handle_t waker);

/**
 * @brief Signal a waker from an ISR
 *
 * @param[in] waker  Retained waker handle, NULL returns false
 *
 * @return
 *       - true   A higher-priority task was woken and the ISR should yield
 *       - false  No yield needed, or waker is NULL
 */
bool claw_lua_waker_wake_from_isr(claw_lua_waker_handle_t waker);

/**
 * @brief Wait until any source becomes ready, timeout_ms elapses, or the job terminates
 *
 *        Raises the pending job termination error when cancelled, past the job deadline, or
 *        exiting. Caller must hold no C locks when calling this function.
 *
 * @param[in]  L           Managed Lua state
 * @param[in]  sources     Array of count wait sources; may be NULL only when count is 0
 * @param[in]  count       Number of sources (at most CLAW_LUA_WAIT_MAX_SOURCES)
 * @param[in]  timeout_ms  Per-call timeout in ms; 0 polls once, CLAW_LUA_WAIT_INFINITE waits without a call timeout
 * @param[out] index       Optional index of the first ready source on CLAW_LUA_WAIT_READY; may be NULL
 *
 * @return
 *       - CLAW_LUA_WAIT_READY    At least one source is ready
 *       - CLAW_LUA_WAIT_TIMEOUT  timeout_ms elapsed with no ready source
 *       - CLAW_LUA_WAIT_STOPPED  Only returned when L is unmanaged or currently in VM cleanup
 */
claw_lua_wait_result_t claw_lua_wait_any(lua_State *L, const claw_lua_wait_source_t *sources,
                                         size_t count, uint32_t timeout_ms, size_t *index);

/**
 * @brief Non-raising variant of claw_lua_wait_any()
 *
 *        Returns CLAW_LUA_WAIT_STOPPED instead of raising so the caller can release borrowed
 *        leases or temporary state before invoking claw_lua_runtime_check_interrupt().
 *
 * @param[in]  L           Managed Lua state
 * @param[in]  sources     Array of count wait sources; may be NULL only when count is 0
 * @param[in]  count       Number of sources (at most CLAW_LUA_WAIT_MAX_SOURCES)
 * @param[in]  timeout_ms  Per-call timeout in ms; 0 polls once, CLAW_LUA_WAIT_INFINITE waits without a call timeout
 * @param[out] index       Optional index of the first ready source on CLAW_LUA_WAIT_READY; may be NULL
 *
 * @return
 *       - CLAW_LUA_WAIT_READY    At least one source is ready
 *       - CLAW_LUA_WAIT_TIMEOUT  timeout_ms elapsed with no ready source
 *       - CLAW_LUA_WAIT_STOPPED  Job cancellation, job deadline, or os.exit interrupted the wait
 */
claw_lua_wait_result_t claw_lua_wait_any_try(lua_State *L, const claw_lua_wait_source_t *sources,
                                             size_t count, uint32_t timeout_ms, size_t *index);

/**
 * @brief Wait until any source becomes ready, an absolute microsecond deadline passes, or the job terminates
 *
 *        Raises the pending job termination error when stopped. Caller must hold no C locks.
 *
 * @param[in]  L            Managed Lua state
 * @param[in]  sources      Array of count wait sources; may be NULL only when count is 0
 * @param[in]  count        Number of sources (at most CLAW_LUA_WAIT_MAX_SOURCES)
 * @param[in]  deadline_us  Absolute esp_timer_get_time() deadline in microseconds; 0 waits without a call deadline
 * @param[out] index        Optional index of the first ready source on CLAW_LUA_WAIT_READY; may be NULL
 *
 * @return
 *       - CLAW_LUA_WAIT_READY    At least one source is ready
 *       - CLAW_LUA_WAIT_TIMEOUT  deadline_us elapsed with no ready source
 *       - CLAW_LUA_WAIT_STOPPED  Only returned when L is unmanaged or currently in VM cleanup
 */
claw_lua_wait_result_t claw_lua_wait_any_until(lua_State *L, const claw_lua_wait_source_t *sources,
                                               size_t count, int64_t deadline_us, size_t *index);

/**
 * @brief Non-raising variant of claw_lua_wait_any_until()
 *
 * @param[in]  L            Managed Lua state
 * @param[in]  sources      Array of count wait sources; may be NULL only when count is 0
 * @param[in]  count        Number of sources (at most CLAW_LUA_WAIT_MAX_SOURCES)
 * @param[in]  deadline_us  Absolute esp_timer_get_time() deadline in microseconds; 0 waits without a call deadline
 * @param[out] index        Optional index of the first ready source on CLAW_LUA_WAIT_READY; may be NULL
 *
 * @return
 *       - CLAW_LUA_WAIT_READY    At least one source is ready
 *       - CLAW_LUA_WAIT_TIMEOUT  deadline_us elapsed with no ready source
 *       - CLAW_LUA_WAIT_STOPPED  Job cancellation, job deadline, or os.exit interrupted the wait
 */
claw_lua_wait_result_t claw_lua_wait_any_until_try(lua_State *L, const claw_lua_wait_source_t *sources,
                                                   size_t count, int64_t deadline_us, size_t *index);

/**
 * @brief Wait for a single source, raising on job termination
 *
 * @param[in] L           Managed Lua state
 * @param[in] source      Wait source (must be non-NULL)
 * @param[in] timeout_ms  Per-call timeout in ms; 0 polls once, CLAW_LUA_WAIT_INFINITE waits without a call timeout
 *
 * @return
 *       - CLAW_LUA_WAIT_READY    Source is ready
 *       - CLAW_LUA_WAIT_TIMEOUT  timeout_ms elapsed before source became ready
 *       - CLAW_LUA_WAIT_STOPPED  Only returned when L is unmanaged or currently in VM cleanup
 */
claw_lua_wait_result_t claw_lua_wait_one(lua_State *L, const claw_lua_wait_source_t *source, uint32_t timeout_ms);

/**
 * @brief Non-raising variant of claw_lua_wait_one()
 *
 * @param[in] L           Managed Lua state
 * @param[in] source      Wait source (must be non-NULL)
 * @param[in] timeout_ms  Per-call timeout in ms; 0 polls once, CLAW_LUA_WAIT_INFINITE waits without a call timeout
 *
 * @return
 *       - CLAW_LUA_WAIT_READY    Source is ready
 *       - CLAW_LUA_WAIT_TIMEOUT  timeout_ms elapsed before source became ready
 *       - CLAW_LUA_WAIT_STOPPED  Job cancellation, job deadline, or os.exit interrupted the wait
 */
claw_lua_wait_result_t claw_lua_wait_one_try(lua_State *L, const claw_lua_wait_source_t *source, uint32_t timeout_ms);

/**
 * @brief Sleep for ms milliseconds, waking immediately and raising on job termination
 *
 * @param[in] L   Managed Lua state
 * @param[in] ms  Sleep duration in milliseconds; 0 acts as a cancellation checkpoint
 */
void claw_lua_sleep_ms(lua_State *L, uint32_t ms);

/**
 * @brief Sleep until an absolute esp_timer_get_time() microsecond deadline, waking immediately on job termination
 *
 * @param[in] L            Managed Lua state
 * @param[in] deadline_us  Absolute microsecond deadline; past timestamps act as a cancellation checkpoint
 */
void claw_lua_sleep_until(lua_State *L, int64_t deadline_us);

/**
 * @brief Attach a cleanup guard to the executing VM's exit list
 *
 *        Safe to call on an already-attached guard (re-attaches at the head). Ignored if L is
 *        unmanaged or already in VM cleanup, or if guard or release is NULL.
 *
 * @param[in] L        Managed Lua state
 * @param[in] guard    Caller-owned guard node that must remain valid until detached or released
 * @param[in] kind     Static-duration diagnostic label; may be NULL
 * @param[in] release  Release callback invoked once on VM teardown
 */
void claw_lua_guard_attach(lua_State *L, claw_lua_guard_t *guard,
                           const char *kind, void (*release)(claw_lua_guard_t *guard));

/**
 * @brief Detach a cleanup guard for early release
 *
 *        Idempotent; NULL or unattached guards are ignored. Must be called from the owning VM task.
 *
 * @param[in] guard  Guard node to detach
 */
void claw_lua_guard_detach(claw_lua_guard_t *guard);

/**
 * @brief Register a wait-source adapter on a Lua userdata metatable
 *
 *        Uses a private runtime key so Lua scripts cannot forge wait sources on tables.
 *
 * @param[in] L         Lua state
 * @param[in] mt_index  Stack index of the metatable table
 * @param[in] adapter   Static-duration adapter struct (must be non-NULL with non-NULL get_source)
 */
void claw_lua_wait_register_metatable(lua_State *L, int mt_index, const claw_lua_wait_adapter_t *adapter);

/**
 * @brief Opaque fixed-capacity ring queue with unified wait-source integration
 *
 *        Supports task and ISR producers pushing fixed-size items to a single Lua job consumer.
 *        When created with a managed lua_State, automatically attaches a VM cleanup guard so the
 *        queue is released if the VM exits before explicit deletion.
 */
typedef struct claw_lua_event_queue_t *claw_lua_event_queue_handle_t;

/**
 * @brief Overflow policy when pushing to a full event queue
 */
typedef enum {
    CLAW_LUA_EVENT_QUEUE_DROP_NEWEST = 0, /*!< Reject the incoming item; push returns false */
    CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,     /*!< Evict the oldest queued item and accept the incoming item */
} claw_lua_event_queue_overflow_t;

/**
 * @brief Callback invoked outside the queue lock when an item is evicted or drained on close
 *
 * @note Never invoked from claw_lua_event_queue_push_from_isr(). Queues fed from ISRs must store
 *       plain value types with on_drop set to NULL.
 *
 * @param[in] item      Pointer to the evicted or drained item bytes
 * @param[in] user_ctx  Caller-supplied context pointer
 */
typedef void (*claw_lua_event_queue_drop_cb_t)(void *item, void *user_ctx);

/**
 * @brief Configuration for claw_lua_event_queue_create()
 */
typedef struct {
    size_t capacity;                          /*!< Maximum number of queued items (must be > 0) */
    size_t item_size;                         /*!< Fixed size of each item in bytes (must be > 0) */
    claw_lua_event_queue_overflow_t overflow; /*!< Overflow policy when the queue is full */
    claw_lua_event_queue_drop_cb_t on_drop;   /*!< Optional destructor for evicted/drained items (task context only) */
    void *drop_ctx;                           /*!< User context passed to on_drop */
    const char *kind;                         /*!< Optional static diagnostic label for the VM guard */
} claw_lua_event_queue_config_t;

/**
 * @brief Statistics snapshot for an event queue
 */
typedef struct {
    size_t count;       /*!< Current number of queued items */
    size_t peak_count;  /*!< Maximum number of queued items observed */
    size_t capacity;    /*!< Configured maximum capacity */
    uint64_t dropped;   /*!< Total number of rejected or evicted items */
    bool closed;        /*!< True once claw_lua_event_queue_close() has been called */
} claw_lua_event_queue_stats_t;

/**
 * @brief Create a fixed-capacity event queue that exposes a standard wait source
 *
 *        When L is a managed VM state, retains the job's waker and attaches a cleanup guard.
 *        Owners with hardware or producer teardown should attach their own guard after creating
 *        the queue so LIFO cleanup stops the producer before deleting the queue.
 *
 * @param[in]  L       Owning managed Lua state, or NULL for standalone caller-managed queues
 * @param[in]  config  Queue configuration (must be non-NULL with positive capacity and item_size)
 * @param[out] out     Created queue handle, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config or out is NULL, or config fields are invalid
 *       - ESP_ERR_NO_MEM       Memory or lock allocation failed
 */
esp_err_t claw_lua_event_queue_create(lua_State *L, const claw_lua_event_queue_config_t *config,
                                      claw_lua_event_queue_handle_t *out);

/**
 * @brief Push one fixed-size item from task context and wake any waiting job
 *
 *        Under CLAW_LUA_EVENT_QUEUE_DROP_NEWEST, returns false when full and caller retains
 *        ownership of item. Under CLAW_LUA_EVENT_QUEUE_DROP_OLDEST, evicts the oldest item
 *        (invoking on_drop outside the lock when configured) and returns true.
 *
 * @param[in] queue  Event queue handle
 * @param[in] item   Pointer to config->item_size bytes to copy into the queue
 *
 * @return
 *       - true   Item accepted into the queue
 *       - false  queue or item is NULL, queue is closed, or queue is full under DROP_NEWEST
 */
bool claw_lua_event_queue_push(claw_lua_event_queue_handle_t queue, const void *item);

/**
 * @brief Push one fixed-size item from an ISR and wake any waiting job
 *
 *        Performs no heap allocation and never invokes on_drop; queues configured with a non-NULL
 *        on_drop callback reject ISR pushes and return false.
 *
 * @param[in]  queue  Event queue handle (caller must quiesce the ISR before deleting the queue)
 * @param[in]  item   Pointer to config->item_size bytes to copy into the queue
 * @param[out] yield  Optional flag set to true when a higher-priority task was woken; may be NULL
 *
 * @return
 *       - true   Item accepted into the queue
 *       - false  queue or item is NULL, queue has on_drop, queue is closed, or full under DROP_NEWEST
 */
bool claw_lua_event_queue_push_from_isr(claw_lua_event_queue_handle_t queue, const void *item, bool *yield);

/**
 * @brief Non-blocking pop of the oldest queued item
 *
 * @param[in]  queue  Event queue handle
 * @param[out] item   Destination buffer of at least config->item_size bytes
 *
 * @return
 *       - true   Item popped into *item
 *       - false  queue or item is NULL, or the queue is empty
 */
bool claw_lua_event_queue_pop(claw_lua_event_queue_handle_t queue, void *item);

/**
 * @brief Obtain a level-triggered wait source for an event queue
 *
 *        Ready when the queue has at least one item or has been closed.
 *
 * @param[in] queue  Event queue handle
 *
 * @return Wait source bound to queue (ops is NULL if queue is NULL)
 */
claw_lua_wait_source_t claw_lua_event_queue_source(claw_lua_event_queue_handle_t queue);

/**
 * @brief Read a consistent statistics snapshot for an event queue
 *
 * @param[in]  queue  Event queue handle, NULL is ignored
 * @param[out] out    Destination statistics struct, NULL is ignored
 */
void claw_lua_event_queue_stats(claw_lua_event_queue_handle_t queue, claw_lua_event_queue_stats_t *out);

/**
 * @brief Close an event queue, rejecting future pushes, draining unread items, and waking any waiter
 *
 *        Idempotent. Does not free the queue handle; pair with claw_lua_event_queue_delete()
 *        after quiescing all producers.
 *
 * @param[in] queue  Event queue handle, NULL is ignored
 */
void claw_lua_event_queue_close(claw_lua_event_queue_handle_t queue);

/**
 * @brief Detach any VM guard, close and drain the queue, and free all resources
 *
 *        Caller must ensure no task or ISR is concurrently calling push or pop on queue.
 *
 * @param[in] queue  Event queue handle, NULL is ignored
 */
void claw_lua_event_queue_delete(claw_lua_event_queue_handle_t queue);

#ifdef __cplusplus
}
#endif
