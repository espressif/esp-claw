/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>

#include "claw_lua_module_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

const claw_lua_module_desc_t *const *app_board_lua_modules_get(size_t *count);

#ifdef __cplusplus
}
#endif
