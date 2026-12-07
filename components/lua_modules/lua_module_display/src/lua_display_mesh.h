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
 * @brief ctx:drawMesh(mesh, options)
 *
 * @param[in] L  Lua state
 *
 * @return 1 Lua result: the number of rasterized triangles
 */
int lua_display_draw_mesh(lua_State *L);

/**
 * @brief Register the mat4, mesh and depth buffer types and add their constructors to the module table on top
 *
 * @param[in] L  Lua state
 */
void lua_display_mesh_open(lua_State *L);

#ifdef __cplusplus
}
#endif
