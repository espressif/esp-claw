/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "esp_err.h"
#include "agent_host.h"
#include "claw_event_router.h"
#include "claw_hw_registry.h"
#include "claw_im_session.h"
#include "claw_lua_runtime.h"
#include "claw_service_ref.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct app_cli_t *app_cli_handle_t;

// Borrowed until app_cli_delete.
typedef struct {
    claw_hw_registry_handle_t hardware;
    claw_lua_runtime_handle_t lua;
    claw_service_ref_handle_t scheduler; // NULL hides the scheduler commands
    claw_event_router_handle_t router;   // NULL hides the `auto` command
    claw_im_session_handle_t sessions;
} app_cli_services_t;

// Create right after agent_host_create: the CLI observer must precede IM and Web.
esp_err_t app_cli_create(agent_host_handle_t agent, app_cli_handle_t *ret_handle);
esp_err_t app_cli_start(app_cli_handle_t handle, const app_cli_services_t *services);
// Stop input first; join after cancelling Agent/Lua work. Delete before agent_host_delete.
void app_cli_request_stop(app_cli_handle_t handle);
esp_err_t app_cli_join(app_cli_handle_t handle, uint32_t timeout_ms);
esp_err_t app_cli_delete(app_cli_handle_t handle);

#ifdef __cplusplus
}
#endif
