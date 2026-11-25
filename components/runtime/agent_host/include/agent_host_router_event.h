/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "agent_host.h"
#include "claw_event.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Router-ready view of one finalized Agent stream event
 */
typedef struct {
    claw_event_t event; /*!< Translated router event; text and payload_json may point into this object or the source view */
    char *text;         /*!< Owned formatted text buffer when allocated (e.g. permission prompt), or NULL */
    char *payload_json; /*!< Owned unformatted JSON payload string backing event.payload_json */
} agent_host_router_event_t;

/**
 * @brief Translate a finalized Agent host stream event into a router event
 *
 *        Release a successful result with agent_host_router_event_free(). Non-routed events
 *        (service notices, streaming fragments, and unknown kinds) return ESP_ERR_NOT_SUPPORTED.
 *
 * @note For events whose text borrows from view (such as OUTPUT_END or ERROR), view must remain
 *       valid while out->event.text is read.
 *
 * @param[in]  view  Source Agent host event view
 * @param[out] out   Allocated router event wrapper; set to NULL on error
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    view or out is NULL, or INPUT_REQUESTED payload is invalid
 *       - ESP_ERR_NOT_SUPPORTED  Event kind is not routed
 *       - ESP_ERR_INVALID_SIZE   Route channel name exceeds router target_channel capacity
 *       - ESP_ERR_NO_MEM         Out of memory or JSON serialization failed
 */
esp_err_t agent_host_router_event_create(const agent_host_event_t *view, agent_host_router_event_t **out);

/**
 * @brief Free a router event allocated by agent_host_router_event_create()
 *
 * @param[in] routed  Router event to free; NULL is ignored
 */
void agent_host_router_event_free(agent_host_router_event_t *routed);

#ifdef __cplusplus
}
#endif
