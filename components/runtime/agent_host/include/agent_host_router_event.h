/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Router view of one finalized Agent stream event.
#pragma once
#include "agent_host.h"
#include "claw_event.h"

typedef struct {
    claw_event_t event; // text and payload_json point into this object
    char *text;
    char *payload_json;
} agent_host_router_event_t;

// ESP_ERR_NOT_SUPPORTED marks events that are never routed (notices, fragments, unknown kinds).
// On success free the result with agent_host_router_event_free().
esp_err_t agent_host_router_event_create(const agent_host_event_t *view, agent_host_router_event_t **out);
void agent_host_router_event_free(agent_host_router_event_t *routed);
