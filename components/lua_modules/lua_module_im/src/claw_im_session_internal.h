/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_im_session_command.h"
esp_err_t claw_im_session_command_run(claw_im_session_handle_t session, agent_host_handle_t service,
                                      const claw_execution_context_t *ctx, const char *message, char *output, size_t output_size);
