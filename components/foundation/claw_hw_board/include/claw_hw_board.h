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
 * @brief Register the selected board's peripheral catalog in the hardware registry
 *
 *        No resources are claimed here; Board Manager drivers claim and release their groups
 *        through the generated lifecycle hooks.
 *
 * @note Call once before esp_board_manager_init().
 *
 * @param[in] registry  Hardware registry handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  registry is NULL, already initialized, or a resource conflicts
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_ERR_INVALID_ARG    Board catalog contains an invalid resource
 *       - ESP_ERR_INVALID_SIZE   Board catalog exceeds temporary buffer capacity
 */
esp_err_t claw_hw_board_init(claw_hw_registry_handle_t registry);

#ifdef __cplusplus
}
#endif
