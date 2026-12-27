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
 *        No resources are claimed here. Every standard peripheral and device gets APP-layer
 *        Board Manager ops that claim and release its group around the generated driver ops.
 *
 * @note Call once from a task before esp_board_manager_init(). Boards that replace driver ops
 *       must edit the Board Manager handle tables in esp_board_runtime_pre_init(); per-name
 *       set_ops overrides on board resources bypass or replace the ownership hooks.
 *
 * @param[in] registry  Hardware registry handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  registry is NULL, already initialized, or a resource conflicts
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_ERR_NOT_FOUND      Board Manager has no driver for a generated resource
 *       - ESP_ERR_INVALID_ARG    Board catalog contains an invalid resource
 *       - ESP_ERR_INVALID_SIZE   Board catalog exceeds temporary buffer capacity
 *       - Others                 Board Manager prepare or set_ops errors
 */
esp_err_t claw_hw_board_init(claw_hw_registry_handle_t registry);

#ifdef __cplusplus
}
#endif
