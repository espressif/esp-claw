/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_event.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef esp_err_t (*claw_event_publish_fn)(const claw_event_t *event);

esp_err_t claw_event_router_publish(const claw_event_t *event);
// Nonblocking queue admission for shared stream consumers. Full queue returns timeout.
esp_err_t claw_event_router_try_publish(const claw_event_t *event);
esp_err_t claw_event_router_publish_message(const char *source_cap,
                                            const char *channel,
                                            const char *chat_id,
                                            const char *text,
                                            const char *sender_id,
                                            const char *message_id);
esp_err_t claw_event_router_publish_session_message(const char *source_cap,
                                                    const char *channel,
                                                    const char *chat_id,
                                                    uint32_t session_id,
                                                    uint32_t request_id,
                                                    const char *text,
                                                    const char *sender_id,
                                                    const char *message_id);
esp_err_t claw_event_router_publish_trigger(const char *source_cap,
                                            const char *event_type,
                                            const char *event_key,
                                            const char *payload_json);

#ifdef __cplusplus
}
#endif
