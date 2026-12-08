/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Default inbox queue depth in items
 */
#define CLAW_IPC_DEFAULT_DEPTH 8

/**
 * @brief Default maximum inbox item payload size in bytes
 */
#define CLAW_IPC_DEFAULT_BYTES 256

/**
 * @brief Maximum configurable inbox queue depth in items
 */
#define CLAW_IPC_MAX_DEPTH 32

/**
 * @brief Maximum configurable inbox item payload size in bytes
 */
#define CLAW_IPC_MAX_BYTES 4096

/**
 * @brief Maximum size of a progress JSON payload in bytes
 */
#define CLAW_IPC_PROGRESS_BYTES 1024

/**
 * @brief Maximum configurable byte-stream ring buffer size in bytes
 */
#define CLAW_IPC_MAX_STREAM_BYTES (64U * 1024U)

/**
 * @brief Lua metatable name for retained IPC sender userdata
 */
#define CLAW_IPC_SENDER_MT "claw.ipc.sender"

/**
 * @brief Instance-bound Lua job mailbox endpoint handle
 *
 *        Outlives a closed job while a driver, observer, or native sender retains a reference.
 *        Native senders must retain an endpoint until detached and release it afterwards.
 */
typedef struct claw_lua_ipc_t *claw_lua_ipc_handle_t;

/**
 * @brief IPC endpoint configuration for job submission
 */
typedef struct {
    unsigned depth, item_bytes; /*!< Inbox queue depth and max item size in bytes; both zero disables the inbox */
    size_t stream_bytes;        /*!< Optional single-writer byte ring capacity with drop-new overflow; 0 disables */
    bool watch;                 /*!< True to attach the parent endpoint as a progress/terminal observer */
    const char *app_id;         /*!< App identifier; set only by native App Service submissions */
    bool background;            /*!< True for background jobs; set only by native App Service submissions */
} claw_lua_ipc_config_t;

/**
 * @brief Wakeup and readiness signal bits for an IPC endpoint
 */
typedef enum {
    CLAW_IPC_INBOX = 1,   /*!< One or more items are queued in the inbox */
    CLAW_IPC_LVGL = 2,    /*!< Level-triggered LVGL/UI readiness signal */
    CLAW_IPC_CANCEL = 4,  /*!< Soft cancellation has been requested */
    CLAW_IPC_DRIVER = 8,  /*!< Edge-triggered driver readiness signal */
    CLAW_IPC_STREAM = 16, /*!< One or more bytes are available in the byte stream */
} claw_ipc_signal_t;

/**
 * @brief Zero-copy object lease passed through an IPC inbox
 *
 *        A successful send transfers ownership of the lease to the endpoint; on failure the caller retains it.
 *        Pointers used as type tags must have static storage duration.
 */
typedef struct {
    const void *type;              /*!< Static-duration pointer identifying the leased object type */
    void *object;                  /*!< Opaque leased object pointer */
    void (*release)(void *object); /*!< Destructor invoked if the endpoint discards the lease on close */
} claw_ipc_lease_t;

/**
 * @brief Get the executing VM's own IPC endpoint
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return Borrowed endpoint handle valid for the lifetime of this VM, or NULL if unavailable
 */
claw_lua_ipc_handle_t claw_lua_ipc_self(lua_State *L);

/**
 * @brief Increment the reference count of an IPC endpoint
 *
 * @param[in] endpoint  IPC endpoint handle, NULL is ignored
 */
void claw_lua_ipc_retain(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Decrement the reference count and free the endpoint when it reaches zero
 *
 * @param[in] endpoint  IPC endpoint handle, NULL is ignored
 */
void claw_lua_ipc_release(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Check whether an IPC endpoint has been closed
 *
 * @param[in] endpoint  IPC endpoint handle
 *
 * @return
 *       - true   Endpoint is closed
 *       - false  Endpoint is open
 */
bool claw_lua_ipc_is_closed(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Get the app identifier associated with a Lua VM
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return Borrowed app ID string, or NULL if not an app job
 */
const char *claw_lua_ipc_app(lua_State *L);

/**
 * @brief Get the app instance identifier associated with a Lua VM
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return Borrowed app instance ID string, or NULL if not an app job
 */
const char *claw_lua_ipc_instance(lua_State *L);

/**
 * @brief Check whether a Lua VM is running as a background job
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return
 *       - true   VM is a background job
 *       - false  VM is not a background job or is unmanaged
 */
bool claw_lua_ipc_background(lua_State *L);

/**
 * @brief Open and retain another job's IPC endpoint within the caller's scope
 *
 *        The target job must share the caller's source, session, principal, and app instance.
 *        Caller must release *out with claw_lua_ipc_release().
 *
 * @param[in]  L    Lua state of a managed VM
 * @param[in]  id   Target job ID
 * @param[out] out  Retained endpoint handle on success, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  L is unmanaged, or id or out is NULL
 *       - ESP_ERR_NOT_FOUND    No matching job exists in the caller's scope
 */
esp_err_t claw_lua_ipc_open(lua_State *L, const char *id, claw_lua_ipc_handle_t *out);

/**
 * @brief Start a detached child Lua job with an IPC endpoint
 *
 *        Inherits parent cancellation, deadline, memory budget, and app instance.
 *        When watch is non-NULL, the caller receives a retained endpoint handle and must release it.
 *
 * @param[in]  L        Parent Lua state
 * @param[in]  request  Child job request
 * @param[in]  config   Optional IPC configuration; NULL disables inbox, stream, and watch
 * @param[out] id       Assigned child job ID
 * @param[out] watch    Optional output receiving a retained handle to the child endpoint; may be NULL
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    L is unmanaged, or request, id, or config is invalid
 *       - ESP_ERR_INVALID_STATE  Parent stop requested, runtime is not started, or job ID collided
 *       - ESP_ERR_INVALID_SIZE   Maximum nested job depth reached
 *       - ESP_ERR_NO_MEM         Out of memory or failed to create worker task
 *       - CLAW_LUA_ERR_BUSY      Job table full, concurrency limit reached, or name/exclusive conflict
 */
esp_err_t claw_lua_ipc_start(lua_State *L, const claw_lua_request_t *request, const claw_lua_ipc_config_t *config,
                             claw_lua_job_id_t id, claw_lua_ipc_handle_t *watch);

/**
 * @brief Submit a top-level Lua job with an IPC endpoint
 *
 *        When endpoint is non-NULL, the caller receives a retained handle and must release it.
 *
 * @param[in]  runtime   Lua runtime handle
 * @param[in]  request   Job request
 * @param[in]  ctx       Trusted execution context
 * @param[in]  config    Optional IPC configuration; NULL disables inbox and stream
 * @param[out] id        Assigned job ID
 * @param[out] endpoint  Optional output receiving a retained handle to the job endpoint; may be NULL
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime, request, ctx, id, or config is invalid
 *       - ESP_ERR_INVALID_STATE  Runtime is not started or job ID collided
 *       - ESP_ERR_NO_MEM         Out of memory or failed to create worker task
 *       - CLAW_LUA_ERR_BUSY      Job table full, concurrency limit reached, or name/exclusive conflict
 */
esp_err_t claw_lua_ipc_submit(claw_lua_runtime_handle_t runtime, const claw_lua_request_t *request,
                              const claw_execution_context_t *ctx, const claw_lua_ipc_config_t *config,
                              claw_lua_job_id_t id, claw_lua_ipc_handle_t *endpoint);

/**
 * @brief Send an untyped byte payload to an endpoint's inbox
 *
 * @param[in] endpoint  Target IPC endpoint handle
 * @param[in] data      Payload bytes; may be NULL only when length is 0
 * @param[in] length    Payload length in bytes
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    data is NULL with non-zero length
 *       - ESP_ERR_NOT_SUPPORTED  endpoint is NULL or has no inbox
 *       - ESP_ERR_INVALID_STATE  endpoint is closed
 *       - ESP_ERR_INVALID_SIZE   length exceeds configured item_bytes
 *       - CLAW_LUA_ERR_BUSY      Inbox queue is full
 */
esp_err_t claw_lua_ipc_send(claw_lua_ipc_handle_t endpoint, const void *data, size_t length);

/**
 * @brief Send a typed byte payload to an endpoint's inbox
 *
 * @param[in] endpoint  Target IPC endpoint handle
 * @param[in] type      Non-NULL static-duration type tag pointer
 * @param[in] data      Payload bytes; may be NULL only when length is 0
 * @param[in] length    Payload length in bytes
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    type is NULL, or data is NULL with non-zero length
 *       - ESP_ERR_NOT_SUPPORTED  endpoint is NULL or has no inbox
 *       - ESP_ERR_INVALID_STATE  endpoint is closed
 *       - ESP_ERR_INVALID_SIZE   length exceeds configured item_bytes
 *       - CLAW_LUA_ERR_BUSY      Inbox queue is full
 */
esp_err_t claw_lua_ipc_send_typed(claw_lua_ipc_handle_t endpoint, const void *type, const void *data, size_t length);

/**
 * @brief Receive the next typed byte payload from an endpoint's inbox
 *
 * @param[in]  endpoint  IPC endpoint handle
 * @param[in]  type      Expected non-NULL static-duration type tag pointer
 * @param[out] buffer    Destination buffer for payload bytes
 * @param[in]  capacity  Destination buffer size in bytes
 * @param[out] length    Actual payload length received in bytes
 *
 * @return
 *       - ESP_OK                    On success
 *       - ESP_ERR_INVALID_ARG       type, buffer, or length is NULL
 *       - ESP_ERR_NOT_SUPPORTED     endpoint is NULL or has no inbox
 *       - ESP_ERR_INVALID_STATE     endpoint is closed
 *       - ESP_ERR_NOT_FINISHED      Inbox is empty
 *       - ESP_ERR_INVALID_RESPONSE  Head item has a different type tag
 *       - ESP_ERR_INVALID_SIZE      Head item exceeds capacity
 */
esp_err_t claw_lua_ipc_recv_typed(claw_lua_ipc_handle_t endpoint, const void *type, void *buffer, size_t capacity, size_t *length);

/**
 * @brief Send a zero-copy object lease to an endpoint's inbox
 *
 *        Transfers ownership of the lease on ESP_OK; on failure the caller retains it.
 *
 * @param[in] endpoint  Target IPC endpoint handle
 * @param[in] lease     Lease to transfer; object, type, and release must be non-NULL
 *
 * @return
 *       - ESP_OK                 Lease transferred
 *       - ESP_ERR_INVALID_ARG    lease.object, lease.type, or lease.release is NULL
 *       - ESP_ERR_NOT_SUPPORTED  endpoint is NULL or has no inbox
 *       - ESP_ERR_INVALID_STATE  endpoint is closed
 *       - CLAW_LUA_ERR_BUSY      Inbox queue is full
 */
esp_err_t claw_lua_ipc_send_lease(claw_lua_ipc_handle_t endpoint, claw_ipc_lease_t lease);

/**
 * @brief Receive the next untyped byte payload from an endpoint's inbox
 *
 * @param[in]  endpoint  IPC endpoint handle
 * @param[out] buffer    Destination buffer for payload bytes
 * @param[in]  capacity  Destination buffer size in bytes
 * @param[out] length    Actual payload length received in bytes
 *
 * @return
 *       - ESP_OK                    On success
 *       - ESP_ERR_INVALID_ARG       buffer or length is NULL
 *       - ESP_ERR_NOT_SUPPORTED     endpoint is NULL or has no inbox
 *       - ESP_ERR_INVALID_STATE     endpoint is closed
 *       - ESP_ERR_NOT_FINISHED      Inbox is empty
 *       - ESP_ERR_INVALID_RESPONSE  Head item is typed or a lease
 *       - ESP_ERR_INVALID_SIZE      Head item exceeds capacity
 */
esp_err_t claw_lua_ipc_recv(claw_lua_ipc_handle_t endpoint, void *buffer, size_t capacity, size_t *length);

/**
 * @brief Receive the next object lease matching a type tag from an endpoint's inbox
 *
 *        Transfers ownership of the lease to the caller on ESP_OK.
 *
 * @param[in]  endpoint  IPC endpoint handle
 * @param[in]  type      Expected non-NULL static-duration type tag pointer
 * @param[out] lease     Received lease
 *
 * @return
 *       - ESP_OK                    On success
 *       - ESP_ERR_INVALID_ARG       type or lease is NULL
 *       - ESP_ERR_NOT_SUPPORTED     endpoint is NULL or has no inbox
 *       - ESP_ERR_INVALID_STATE     endpoint is closed
 *       - ESP_ERR_NOT_FINISHED      Inbox is empty
 *       - ESP_ERR_INVALID_RESPONSE  Head item has a different type tag
 */
esp_err_t claw_lua_ipc_recv_lease(claw_lua_ipc_handle_t endpoint, const void *type, claw_ipc_lease_t *lease);

/**
 * @brief Get the configured maximum inbox item size for an endpoint
 *
 * @param[in] endpoint  IPC endpoint handle, NULL returns 0
 *
 * @return Maximum item payload size in bytes, or 0 if endpoint is NULL or has no inbox
 */
size_t claw_lua_ipc_item_bytes(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Post signal bits and wake an endpoint
 *
 * @param[in] endpoint  IPC endpoint handle, NULL is ignored
 * @param[in] bits      Bitmask of claw_ipc_signal_t flags to set; 0 wakes without setting bits
 */
void claw_lua_ipc_signal(claw_lua_ipc_handle_t endpoint, unsigned bits);

/**
 * @brief Clear signal bits on an endpoint
 *
 * @note Clear level-triggered driver/UI state under the same producer lock used to set it.
 *
 * @param[in] endpoint  IPC endpoint handle, NULL is ignored
 * @param[in] bits      Bitmask of claw_ipc_signal_t flags to clear
 */
void claw_lua_ipc_clear_signal(claw_lua_ipc_handle_t endpoint, unsigned bits);

/**
 * @brief Post CLAW_IPC_DRIVER and wake an endpoint from an ISR
 *
 * @note ISR may only post a driver-ready signal to a retained endpoint. Detach and quiesce the ISR
 *       before releasing the endpoint.
 *
 * @param[in] endpoint  Retained IPC endpoint handle, NULL returns false
 *
 * @return
 *       - true   A higher-priority task was woken (caller should yield from ISR)
 *       - false  No yield needed, or endpoint is NULL
 */
bool claw_lua_ipc_signal_from_isr(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Poll ready signals on an endpoint
 *
 *        Consumes edge-triggered signal bits selected by mask except CLAW_IPC_LVGL, and synthesizes
 *        level-triggered bits from inbox, stream, and cancellation state.
 *
 * @param[in] endpoint  IPC endpoint handle, NULL returns 0
 * @param[in] mask      Bitmask of claw_ipc_signal_t flags to query
 *
 * @return Bitmask of ready signals within mask
 */
unsigned claw_lua_ipc_ready(claw_lua_ipc_handle_t endpoint, unsigned mask);

/**
 * @brief Non-consuming readiness probe for signals on an endpoint
 *
 *        Unlike claw_lua_ipc_ready(), this does not clear edge-triggered signal bits.
 *
 * @param[in] endpoint  IPC endpoint handle, NULL returns 0
 * @param[in] mask      Bitmask of claw_ipc_signal_t flags to query
 *
 * @return Bitmask of currently ready signals within mask
 */
unsigned claw_lua_ipc_peek_ready(claw_lua_ipc_handle_t endpoint, unsigned mask);

/**
 * @brief Sleep until the endpoint is woken or an absolute deadline passes
 *
 * @param[in] endpoint     IPC endpoint handle, NULL returns false
 * @param[in] deadline_us  Absolute deadline in esp_timer_get_time() microseconds; 0 waits indefinitely
 *
 * @return
 *       - true   Woken or time remains before deadline_us
 *       - false  endpoint is NULL or deadline_us expired
 */
bool claw_lua_ipc_sleep(claw_lua_ipc_handle_t endpoint, int64_t deadline_us);

/**
 * @brief Request cooperative soft cancellation of the job owning an endpoint
 *
 * @param[in] endpoint  IPC endpoint handle
 *
 * @return
 *       - ESP_OK                 Soft cancel requested and endpoint woken
 *       - ESP_ERR_INVALID_ARG    endpoint is NULL
 *       - ESP_ERR_INVALID_STATE  endpoint is closed
 */
esp_err_t claw_lua_ipc_request_cancel(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Check whether soft cancellation has been requested on an endpoint
 *
 * @param[in] endpoint  IPC endpoint handle, NULL returns false
 *
 * @return
 *       - true   Soft cancel has been requested
 *       - false  Not requested, or endpoint is NULL
 */
bool claw_lua_ipc_cancel_requested(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Publish a JSON progress snapshot for observers watching this endpoint
 *
 * @param[in] endpoint  IPC endpoint handle
 * @param[in] json      Progress JSON bytes
 * @param[in] length    Payload length in bytes, at most CLAW_IPC_PROGRESS_BYTES
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    endpoint or json is NULL
 *       - ESP_ERR_INVALID_SIZE   length exceeds CLAW_IPC_PROGRESS_BYTES
 *       - ESP_ERR_INVALID_STATE  endpoint is closed
 *       - ESP_ERR_NO_MEM         Progress buffer allocation exceeded the VM budget
 */
esp_err_t claw_lua_ipc_progress(claw_lua_ipc_handle_t endpoint, const char *json, size_t length);

/**
 * @brief Check whether a watched endpoint has new progress or reached terminal state
 *
 * @param[in]  endpoint  Watched IPC endpoint handle
 * @param[in]  sequence  Last progress sequence number seen by the observer
 * @param[out] terminal  Set to true once the watched job has reached terminal state
 *
 * @return
 *       - true   Current progress sequence differs from sequence
 *       - false  Progress sequence unchanged
 */
bool claw_lua_ipc_observed(claw_lua_ipc_handle_t endpoint, uint64_t sequence, bool *terminal);

/**
 * @brief Copy the latest progress JSON and sequence number from a watched endpoint
 *
 *        Caller owns *json and must free it with free() or claw_lua_runtime_buffer_free().
 *
 * @param[in]  endpoint  Watched IPC endpoint handle
 * @param[out] sequence  Sequence number of the returned progress snapshot
 * @param[out] json      Newly allocated progress JSON string, NULL on failure
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_NOT_FINISHED  No progress has been published yet
 *       - ESP_ERR_NO_MEM        Out of memory
 */
esp_err_t claw_lua_ipc_read_progress(claw_lua_ipc_handle_t endpoint, uint64_t *sequence, char **json);

/**
 * @brief Detach any observer watching an endpoint
 *
 * @param[in] endpoint  IPC endpoint handle, NULL is ignored
 */
void claw_lua_ipc_unwatch(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Runtime statistics snapshot for an IPC endpoint
 */
typedef struct {
    unsigned queued, peak_queued, backing_allocations; /*!< Current/peak inbox item counts and backing allocations */
    size_t stream_available, stream_capacity;          /*!< Available and total byte-stream capacity in bytes */
    uint64_t dropped_bytes;                            /*!< Total stream bytes dropped due to ring overflow */
} claw_lua_ipc_stats_t;

/**
 * @brief Read statistics for an IPC endpoint
 *
 * @param[in]  endpoint  IPC endpoint handle
 * @param[out] out       Destination statistics struct
 */
void claw_lua_ipc_stats(claw_lua_ipc_handle_t endpoint, claw_lua_ipc_stats_t *out);

/**
 * @brief Claim exclusive writer ownership of an endpoint's byte stream
 *
 * @param[in] endpoint  IPC endpoint handle
 *
 * @return
 *       - ESP_OK                 Writer ownership claimed
 *       - ESP_ERR_NOT_SUPPORTED  endpoint is NULL or has no byte stream
 *       - ESP_ERR_INVALID_STATE  endpoint is closed
 *       - CLAW_LUA_ERR_BUSY      Another writer already holds the stream
 */
esp_err_t claw_lua_ipc_stream_claim(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Release writer ownership of an endpoint's byte stream
 *
 * @param[in] endpoint  IPC endpoint handle, NULL is ignored
 */
void claw_lua_ipc_stream_detach(claw_lua_ipc_handle_t endpoint);

/**
 * @brief Write bytes to a claimed endpoint byte stream with drop-new overflow
 *
 *        Bytes that do not fit in remaining ring space are dropped and counted in dropped_bytes.
 *
 * @param[in]  endpoint  IPC endpoint handle
 * @param[in]  data      Source bytes
 * @param[in]  bytes     Number of bytes to write
 * @param[out] written   Actual number of bytes written into the ring
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    endpoint, data, or written is NULL
 *       - ESP_ERR_INVALID_STATE  endpoint is closed or stream has not been claimed by a writer
 */
esp_err_t claw_lua_ipc_stream_write(claw_lua_ipc_handle_t endpoint, const void *data, size_t bytes, size_t *written);

/**
 * @brief Read available bytes from an endpoint's byte stream
 *
 * @param[in]  endpoint  IPC endpoint handle
 * @param[out] buffer    Destination buffer
 * @param[in]  capacity  Destination buffer size in bytes
 * @param[out] length    Actual number of bytes read
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    endpoint, buffer, or length is NULL, or endpoint has no byte stream
 *       - ESP_ERR_INVALID_STATE  endpoint is closed
 */
esp_err_t claw_lua_ipc_stream_read(claw_lua_ipc_handle_t endpoint, void *buffer, size_t capacity, size_t *length);

/**
 * @brief Validate and extract a retained IPC sender handle from the Lua stack
 *
 *        Shared by media bindings; the Lua userdata owns one reference. Raises a Lua error
 *        if the argument has the wrong metatable or is closed.
 *
 * @param[in] L      Lua state
 * @param[in] index  Lua stack index of the sender userdata
 *
 * @return Borrowed IPC endpoint handle owned by the Lua userdata
 */
claw_lua_ipc_handle_t claw_lua_ipc_check_sender(lua_State *L, int index);

/**
 * @brief Validate and extract an active native buffer handle from the Lua stack
 *
 *        Raises a Lua error if the argument has the wrong metatable or has been released.
 *
 * @param[in] L      Lua state
 * @param[in] index  Lua stack index of the buffer userdata
 *
 * @return Borrowed native buffer handle
 */
claw_lua_buffer_handle_t claw_lua_buffer_check(lua_State *L, int index);

#ifdef __cplusplus
}
#endif
