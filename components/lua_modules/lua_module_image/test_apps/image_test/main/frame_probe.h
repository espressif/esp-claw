/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the `frame_probe` test module: synthetic frames plus backing-storage checks.
 *
 * @param L Lua state
 * @return Number of values pushed (the module table)
 */
int frame_probe_open(lua_State *L);

#ifdef __cplusplus
}
#endif
