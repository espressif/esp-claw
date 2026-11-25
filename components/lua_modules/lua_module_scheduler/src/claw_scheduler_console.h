/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_service_ref.h"
#include "claw_scheduler.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the `scheduler` console command
 *
 *        Each command invocation leases the scheduler through the service reference, so a
 *        disabled scheduler is reported cleanly rather than accessed.
 *
 * @note The borrowed service reference must outlive the console.
 *
 * @param[in] scheduler  Borrowed scheduler service reference handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  scheduler is NULL
 *       - Others               Error from esp_console_cmd_register()
 */
esp_err_t claw_scheduler_console_register(claw_service_ref_handle_t scheduler);

#ifdef __cplusplus
}
#endif
