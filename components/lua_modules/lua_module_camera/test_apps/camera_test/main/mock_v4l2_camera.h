/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

void mock_v4l2_reset(void);
uint32_t mock_v4l2_active_fds(void);
uint32_t mock_v4l2_mapped_buffers(void);
int luaopen_cam_mock(lua_State *L);

#ifdef __cplusplus
}
#endif
