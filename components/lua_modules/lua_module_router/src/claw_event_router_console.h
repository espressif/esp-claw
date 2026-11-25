/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_event_router.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Callback injecting a synthetic chat message as if received by an IM channel
 *
 *        Owned by the IM layer and invoked by `auto emit_message`.
 *
 * @param[in] source   Producer source name
 * @param[in] channel  IM channel name
 * @param[in] chat_id  Target chat identifier
 * @param[in] text     Message text
 * @param[in] ctx      User context from claw_event_router_console_config_t
 *
 * @return
 *       - ESP_OK  Message injected
 *       - Others  Injection error from IM layer
 */
typedef esp_err_t (*claw_event_router_console_emit_message_fn)(const char *source, const char *channel,
                                                               const char *chat_id, const char *text, void *ctx);

/**
 * @brief Configuration for the event router console command
 */
typedef struct {
    claw_event_router_handle_t router;                      /*!< Event router handle (required) */
    claw_event_router_console_emit_message_fn emit_message; /*!< Optional callback; NULL disables `auto emit_message` */
    void *emit_message_ctx;                                 /*!< User context passed to emit_message */
} claw_event_router_console_config_t;

/**
 * @brief Register the `auto` console command for router rule inspection, editing, and test events
 *
 * @note config and the handles it contains are borrowed until the console is deleted.
 *
 * @param[in] config  Console configuration with non-NULL config->router
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config or config->router is NULL
 *       - Others               Error from esp_console_cmd_register()
 */
esp_err_t claw_event_router_console_register(const claw_event_router_console_config_t *config);

#ifdef __cplusplus
}
#endif
