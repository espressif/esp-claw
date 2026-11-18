/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_lua_runtime.h"
// Borrowed runtime must remain alive until the console is stopped/unregistered.
esp_err_t claw_lua_console_register(claw_lua_runtime_handle_t runtime);
