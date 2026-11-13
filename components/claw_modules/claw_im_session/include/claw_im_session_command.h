/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "claw_agent_service.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

bool claw_im_session_command_matches(const char *message);

esp_err_t claw_im_session_command_execute_message(
    claw_agent_service_handle_t service, const claw_execution_context_t *ctx,
    const char *message,
    char *output,
    size_t output_size);

#ifdef __cplusplus
}
#endif
