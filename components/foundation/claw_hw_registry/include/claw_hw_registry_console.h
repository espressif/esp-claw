/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_hw_registry.h"
// Registers the `hwmap` command. The borrowed registry must outlive the console.
esp_err_t claw_hw_registry_console_register(claw_hw_registry_handle_t registry);
