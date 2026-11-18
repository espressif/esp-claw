/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_service_ref.h"
#include "claw_scheduler.h"
// Registers the `scheduler` command. The borrowed ref must outlive the console;
// each command leases the service, so a disabled scheduler is reported, not used.
esp_err_t claw_scheduler_console_register(claw_service_ref_handle_t scheduler);
