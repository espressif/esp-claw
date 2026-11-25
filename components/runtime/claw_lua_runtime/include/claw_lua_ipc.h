/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Instance-bound Lua job mailboxes. Native senders retain an endpoint until detached.
#pragma once
#include "claw_lua_module.h"

#define CLAW_IPC_DEFAULT_DEPTH 8
#define CLAW_IPC_DEFAULT_BYTES 256
#define CLAW_IPC_MAX_DEPTH 32
#define CLAW_IPC_MAX_BYTES 4096
#define CLAW_IPC_PROGRESS_BYTES 1024
#define CLAW_IPC_MAX_STREAM_BYTES (64U * 1024U)
#define CLAW_IPC_SENDER_MT "claw.ipc.sender"

typedef struct claw_lua_ipc_t *claw_lua_ipc_handle_t;
typedef struct {
    unsigned depth, item_bytes; // Both zero for a job without an inbox.
    size_t stream_bytes; // Optional single-writer byte ring with drop-new overflow.
    bool watch;
    const char *app_id;        // Only native App Service submissions set these.
    bool background;
} claw_lua_ipc_config_t;

typedef enum {
    CLAW_IPC_INBOX = 1,
    CLAW_IPC_LVGL = 2,
    CLAW_IPC_CANCEL = 4,
    CLAW_IPC_DRIVER = 8,
    CLAW_IPC_STREAM = 16,
} claw_ipc_signal_t;

// A successful send transfers the lease. On failure the caller retains it.
// Pointers used as type tags must have static storage duration.
typedef struct {
    const void *type;
    void *object;
    void (*release)(void *object);
} claw_ipc_lease_t;

claw_lua_ipc_handle_t claw_lua_ipc_self(lua_State *L); // borrowed for this VM
void claw_lua_ipc_retain(claw_lua_ipc_handle_t endpoint);
void claw_lua_ipc_release(claw_lua_ipc_handle_t endpoint);
bool claw_lua_ipc_is_closed(claw_lua_ipc_handle_t endpoint);
const char *claw_lua_ipc_app(lua_State *L);
const char *claw_lua_ipc_instance(lua_State *L);
bool claw_lua_ipc_background(lua_State *L);
esp_err_t claw_lua_ipc_open(lua_State *L, const char *id, claw_lua_ipc_handle_t *out);
esp_err_t claw_lua_ipc_start(lua_State *L, const claw_lua_request_t *request, const claw_lua_ipc_config_t *config,
                             claw_lua_job_id_t id, claw_lua_ipc_handle_t *watch);
esp_err_t claw_lua_ipc_submit(claw_lua_runtime_handle_t runtime, const claw_lua_request_t *request,
                              const claw_execution_context_t *ctx, const claw_lua_ipc_config_t *config,
                              claw_lua_job_id_t id, claw_lua_ipc_handle_t *endpoint);
esp_err_t claw_lua_ipc_send(claw_lua_ipc_handle_t endpoint, const void *data, size_t length);
esp_err_t claw_lua_ipc_send_typed(claw_lua_ipc_handle_t endpoint, const void *type, const void *data, size_t length);
esp_err_t claw_lua_ipc_recv_typed(claw_lua_ipc_handle_t endpoint, const void *type, void *buffer, size_t capacity, size_t *length);
esp_err_t claw_lua_ipc_send_lease(claw_lua_ipc_handle_t endpoint, claw_ipc_lease_t lease);
esp_err_t claw_lua_ipc_recv(claw_lua_ipc_handle_t endpoint, void *buffer, size_t capacity, size_t *length);
esp_err_t claw_lua_ipc_recv_lease(claw_lua_ipc_handle_t endpoint, const void *type, claw_ipc_lease_t *lease);
size_t claw_lua_ipc_item_bytes(claw_lua_ipc_handle_t endpoint);
void claw_lua_ipc_signal(claw_lua_ipc_handle_t endpoint, unsigned bits);
// Clear level-triggered driver/UI state under the same producer lock used to set it.
void claw_lua_ipc_clear_signal(claw_lua_ipc_handle_t endpoint, unsigned bits);
// ISR may only post a driver-ready signal to a retained endpoint. Detach/quiesce the ISR before release.
bool claw_lua_ipc_signal_from_isr(claw_lua_ipc_handle_t endpoint);
unsigned claw_lua_ipc_ready(claw_lua_ipc_handle_t endpoint, unsigned mask);
bool claw_lua_ipc_sleep(claw_lua_ipc_handle_t endpoint, int64_t deadline_us); // absolute; zero means indefinite
esp_err_t claw_lua_ipc_request_cancel(claw_lua_ipc_handle_t endpoint);
bool claw_lua_ipc_cancel_requested(claw_lua_ipc_handle_t endpoint);
esp_err_t claw_lua_ipc_progress(claw_lua_ipc_handle_t endpoint, const char *json, size_t length);
bool claw_lua_ipc_observed(claw_lua_ipc_handle_t endpoint, uint64_t sequence, bool *terminal);
esp_err_t claw_lua_ipc_read_progress(claw_lua_ipc_handle_t endpoint, uint64_t *sequence, char **json);
void claw_lua_ipc_unwatch(claw_lua_ipc_handle_t endpoint);
typedef struct {
    unsigned queued, peak_queued, backing_allocations;
    size_t stream_available, stream_capacity;
    uint64_t dropped_bytes;
} claw_lua_ipc_stats_t;
void claw_lua_ipc_stats(claw_lua_ipc_handle_t endpoint, claw_lua_ipc_stats_t *out);
esp_err_t claw_lua_ipc_stream_claim(claw_lua_ipc_handle_t endpoint);
void claw_lua_ipc_stream_detach(claw_lua_ipc_handle_t endpoint);
esp_err_t claw_lua_ipc_stream_write(claw_lua_ipc_handle_t endpoint, const void *data, size_t bytes, size_t *written);
esp_err_t claw_lua_ipc_stream_read(claw_lua_ipc_handle_t endpoint, void *buffer, size_t capacity, size_t *length);
// Lua handle access shared by media bindings. Owned userdata holds one reference.
claw_lua_ipc_handle_t claw_lua_ipc_check_sender(lua_State *L, int index);
claw_lua_buffer_handle_t claw_lua_buffer_check(lua_State *L, int index);
