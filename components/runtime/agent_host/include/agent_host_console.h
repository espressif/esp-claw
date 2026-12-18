/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "agent_host.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Console Agent command controller handle
 *
 *        Provides CLI commands (ask, ask_once, session, respond, skill) backed by CLI-owned
 *        ephemeral sessions on an agent_host instance.
 */
typedef struct agent_host_console_t *agent_host_console_handle_t;

/**
 * @brief Create a console Agent controller and register its claiming observer
 *
 * @note Create before registering other observers so events for CLI-owned sessions are claimed
 *       before reaching IM, Web, or the event router. The agent handle is borrowed and must outlive
 *       the console controller.
 *
 * @param[in]  agent       Borrowed Agent host handle
 * @param[out] ret_handle  Created console controller handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  agent or ret_handle is NULL
 *       - ESP_ERR_NO_MEM       Out of memory or observer table is full
 *       - Others               Error from agent_host_add_observer()
 */
esp_err_t agent_host_console_create(agent_host_handle_t agent, agent_host_console_handle_t *ret_handle);

/**
 * @brief Register Agent CLI commands with esp_console
 *
 * @note Call from the console engine's registration hook; registered commands borrow handle until
 *       the console engine is deleted.
 *
 * @param[in] handle  Console controller handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from esp_console_cmd_register()
 */
esp_err_t agent_host_console_register_commands(agent_host_console_handle_t handle);

/**
 * @brief Register only the standalone `skill` CLI command with esp_console
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from esp_console_cmd_register()
 */
esp_err_t agent_host_console_register_skill_command(void);

/**
 * @brief Unregister the claiming observer and delete the console controller
 *
 * @note Call after the console engine is deleted and before agent_host_delete().
 *
 * @param[in] handle  Console controller handle; NULL is ignored
 *
 * @return
 *       - ESP_OK  On success, or handle is NULL
 *       - Others  Error from agent_host_remove_observer()
 */
esp_err_t agent_host_console_delete(agent_host_console_handle_t handle);

#ifdef __cplusplus
}
#endif
