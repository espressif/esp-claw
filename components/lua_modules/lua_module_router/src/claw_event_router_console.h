/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_event_router.h"

// Injects a chat message as if received by an IM channel; owned by the IM layer.
typedef esp_err_t (*claw_event_router_console_emit_message_fn)(const char *source, const char *channel,
                                                               const char *chat_id, const char *text, void *ctx);
typedef struct {
    claw_event_router_handle_t router;                      /*!< Required */
    claw_event_router_console_emit_message_fn emit_message; /*!< NULL disables `auto emit_message` */
    void *emit_message_ctx;
} claw_event_router_console_config_t;

// Registers the `auto` command. The config and its handles are borrowed until the console is deleted.
esp_err_t claw_event_router_console_register(const claw_event_router_console_config_t *config);
