/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "esp_err.h"
#include "claw_hw_registry.h"
#include "claw_agent_service.h"

#ifdef __cplusplus
extern "C" {
#endif

bool app_claw_cli_observe(const claw_agent_service_event_t *event, void *ctx, esp_err_t *error);

esp_err_t app_claw_cli_start(claw_hw_registry_handle_t registry);
// Stop input first; join after cancelling Agent/Lua work. Delete only after the
// Agent event source has stopped, so no borrowed observer is still using state.
void app_claw_cli_request_stop(void);
esp_err_t app_claw_cli_join(uint32_t timeout_ms);
esp_err_t app_claw_cli_delete(void);

#ifdef __cplusplus
}
#endif
