/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native glue between the Agent, the event router, IM and the scheduler.
#pragma once

#include <stdbool.h>
#include "agent_host.h"
#include "claw_event_router.h"
#include "claw_im_host.h"
#include "claw_scheduler_service.h"
#include "claw_app_service.h"
#include "wifi_manager.h"

#define APP_ROUTER_AGENT_PRINCIPAL     "native-agent-egress"
#define APP_ROUTER_SCHEDULER_PRINCIPAL "native-scheduler"
#define APP_WIFI_EVENT_SOURCE          "wifi"
#define APP_WIFI_EVENT_KEY             "sta"
#define APP_WIFI_EVENT_CONNECTED       "connected"
#define APP_WIFI_EVENT_DISCONNECTED    "disconnected"

// Borrowed handles, passed as ctx to every callback below. Unset services stay NULL.
typedef struct {
    agent_host_handle_t agent;
    claw_event_router_handle_t router;
    claw_im_host_handle_t im;
    claw_scheduler_service_handle_t scheduler;
    claw_app_service_handle_t apps;
    wifi_manager_handle_t wifi;
} app_bridges_t;

// agent_host sink: records IM approval prompts, then publishes to the router. OUTPUT_END returns
// ESP_ERR_NOT_FINISHED while the router is full.
esp_err_t app_bridges_agent_event(const agent_host_event_t *event, void *ctx);

// Router actions and result callback.
esp_err_t app_bridges_app_command(void *ctx, const claw_execution_context_t *host, const char *rule,
                                  const char *app_id, const char *command, const char *payload_json, claw_router_command_id_t reply_id);
esp_err_t app_bridges_agent_input(void *ctx, const claw_event_router_input_t *input,
                                  const claw_event_router_action_context_t *action);
esp_err_t app_bridges_send_message(void *ctx, const claw_event_router_message_t *input,
                                   const claw_event_router_action_context_t *action);
void app_bridges_on_result(const claw_event_t *event, const claw_event_router_result_t *result,
                           const claw_execution_context_t *execution, void *ctx);

// Trusted native ingress; Lua publishers use their own host context instead.
esp_err_t app_bridges_publish_im(const claw_event_t *event, void *ctx);
esp_err_t app_bridges_publish_schedule(const claw_event_t *event, void *ctx);
void app_bridges_time_synced(bool had_valid_time, void *ctx);
// Adapts the wifi_manager STA connection state to the network_ready callbacks of IM and time sync.
bool app_bridges_network_ready(void *ctx);
// wifi_manager listener: publishes station link changes as source "wifi" router events.
void app_bridges_wifi_event(const wifi_manager_event_t *event, void *ctx);
