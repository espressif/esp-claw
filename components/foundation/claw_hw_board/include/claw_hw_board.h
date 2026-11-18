/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_hw_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Register the selected board's peripheral catalog in the hardware registry
 *
 *         Call once before esp_board_manager_init(); no resources are claimed here. Board Manager
 *         drivers then claim and release their groups through the generated lifecycle hooks.
 */
esp_err_t claw_hw_board_init(claw_hw_registry_handle_t registry);

#ifdef __cplusplus
}
#endif
