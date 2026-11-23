/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Console Agent commands (ask, ask_once, session, respond, skill) over CLI-owned Sessions.
#pragma once
#include "agent_host.h"

typedef struct agent_host_console_t *agent_host_console_handle_t;

// Registers the claiming observer. Create before other observers so events of
// CLI-owned Sessions never reach IM, Web or the router. The agent is borrowed.
esp_err_t agent_host_console_create(agent_host_handle_t agent, agent_host_console_handle_t *ret_handle);
// Call from the console engine's register hook; commands borrow the handle.
esp_err_t agent_host_console_register_commands(agent_host_console_handle_t handle);
// Call after the console engine is deleted and before agent_host_delete.
esp_err_t agent_host_console_delete(agent_host_console_handle_t handle);
