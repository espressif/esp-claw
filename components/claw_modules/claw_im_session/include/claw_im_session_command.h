/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "claw_im_session.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

bool claw_im_session_command_matches(const char *message);

// A preallocated complete response; smaller buffers fail before command side effects.
#define CLAW_IM_SESSION_COMMAND_BYTES 8192
esp_err_t claw_im_session_command(claw_im_session_handle_t session, const claw_execution_context_t *ctx,
                                  const char *message, char *output, size_t output_size);

#ifdef __cplusplus
}
#endif
