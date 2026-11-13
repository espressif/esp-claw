/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_agent_service.h"
#include "claw_im_session.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Temporary old-router RPC bridge. Borrows the application-owned service.
 * Remove with the router action migration; add no new RPC callers. */
esp_err_t cap_agent_register_group(claw_agent_service_handle_t service, claw_im_session_handle_t im);

#ifdef __cplusplus
}
#endif
