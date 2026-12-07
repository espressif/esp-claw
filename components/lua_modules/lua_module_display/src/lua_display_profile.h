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

/**
 * @brief Create the per-state draw profile; call after the context metatable exists
 *
 * @param[in] L  Lua state
 */
void lua_display_profile_open(lua_State *L);

/**
 * @brief canvas:profile(enabled): time context draw calls by primitive category
 *
 *        Enabling wraps the draw methods with timing closures and resets the counters; disabling restores the
 *        original methods, so a disabled profile costs nothing.
 *
 * @param[in] L  Lua state with the screen at 1 and a boolean at 2
 *
 * @return 0
 */
int lua_display_profile_method(lua_State *L);

/**
 * @brief Reset the profile counters at the start of a frame
 *
 * @param[in] L  Lua state
 */
void lua_display_profile_frame_start(lua_State *L);

/**
 * @brief Add a cost field to the stats table on top of the stack while profiling is enabled
 *
 * @param[in] L        Lua state with the stats table on top
 * @param[in] draw_us  Frame draw time used to derive the time spent outside draw calls
 */
void lua_display_profile_push(lua_State *L, uint32_t draw_us);

#ifdef __cplusplus
}
#endif
