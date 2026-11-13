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

// Returns one malloc-owned complete user message, released with free().
esp_err_t claw_im_session_command(claw_im_session_handle_t session, const claw_execution_context_t *ctx,
                                  const char *message, char **out);

#ifdef __cplusplus
}
#endif
