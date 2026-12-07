/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "lauxlib.h"
#include "lua_display_context.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Text methods of a context: fillText, measureText, fillTextBox and measureTextBox
 */
extern const luaL_Reg lua_display_text_methods[];

/**
 * @brief Parse a CSS font value such as "16px Inter, sans-serif"
 *
 *        Style and weight keywords before the size are accepted and ignored. The first family loaded with
 *        display.loadFont() is used; a generic family, or no loaded one, selects the built-in font. Pushes
 *        the selected font face, or nil for the built-in font.
 *
 * @param[in]  L      Lua state
 * @param[in]  index  Stack index of the value
 * @param[out] size   Font size in pixels
 *
 * @return Selected font face, or NULL for the built-in font; raises a Lua error on invalid syntax
 */
lua_display_font_t *lua_display_font_parse(lua_State *L, int index, int *size);

/**
 * @brief Push the font value for a face and size, such as "16px Inter"
 *
 * @param[in] L     Lua state
 * @param[in] font  Font face, or NULL for the built-in font
 * @param[in] size  Font size in pixels
 */
void lua_display_font_push_name(lua_State *L, const lua_display_font_t *font, int size);

/**
 * @brief Register the font face type and registry and add display.loadFont to the module table on top
 *
 * @param[in] L  Lua state
 */
void lua_display_text_open(lua_State *L);

#ifdef __cplusplus
}
#endif
