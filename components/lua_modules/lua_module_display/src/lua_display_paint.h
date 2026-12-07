/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "canvas2d.h"
#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief CanvasGradient userdata; its LUT is rebuilt lazily after a color stop is added
 */
typedef struct {
    canvas2d_gradient_t gradient;                       /*!< Built gradient, valid while built is true */
    canvas2d_stop_t stops[CANVAS2D_GRADIENT_MAX_STOPS]; /*!< Stops sorted by offset, insertion order for ties */
    uint8_t count;                                      /*!< Number of stops */
    bool radial;                                        /*!< Radial instead of linear */
    bool built;                                         /*!< gradient matches the stops */
    bool drawable;                                      /*!< The built gradient paints anything */
    uint32_t version;                                   /*!< Incremented whenever the stops change */
    float x0, y0, x1, y1, radius;                       /*!< Geometry; radial uses x0, y0 and radius */
} lua_display_gradient_t;

/**
 * @brief Raise a Lua error naming the failed display operation and the ESP-IDF error
 *
 * @param[in] L          Lua state
 * @param[in] operation  Operation name
 * @param[in] err        Error code
 *
 * @return Never returns normally
 */
int lua_display_error(lua_State *L, const char *operation, esp_err_t err);

/**
 * @brief Check that a Lua value is an integer within the C int range
 *
 * @param[in] L      Lua state
 * @param[in] index  Stack index
 * @param[in] name   Argument name for errors
 *
 * @return Integer value; raises a Lua error otherwise
 */
int lua_display_check_int(lua_State *L, int index, const char *name);

/**
 * @brief Check that a Lua value is a finite number
 *
 * @param[in] L      Lua state
 * @param[in] index  Stack index
 * @param[in] name   Argument name for errors
 *
 * @return Number value; raises a Lua error otherwise
 */
float lua_display_check_float(lua_State *L, int index, const char *name);

/**
 * @brief Push a raw table field without invoking metamethods
 *
 * @param[in] L      Lua state
 * @param[in] table  Stack index of the table
 * @param[in] field  Field name
 */
void lua_display_raw_field(lua_State *L, int table, const char *field);

/**
 * @brief Read an optional integer table field
 *
 * @param[in] L         Lua state
 * @param[in] table     Stack index of the table
 * @param[in] field     Field name
 * @param[in] fallback  Value used when the field is nil
 *
 * @return Field value; raises a Lua error if it is not an integer
 */
int lua_display_field_int(lua_State *L, int table, const char *field, int fallback);

/**
 * @brief Read an optional finite number table field
 *
 * @param[in] L         Lua state
 * @param[in] table     Stack index of the table
 * @param[in] field     Field name
 * @param[in] fallback  Value used when the field is nil
 *
 * @return Field value; raises a Lua error if it is not a finite number
 */
float lua_display_field_float(lua_State *L, int table, const char *field, float fallback);

/**
 * @brief Read an optional boolean table field
 *
 * @param[in] L         Lua state
 * @param[in] table     Stack index of the table
 * @param[in] field     Field name
 * @param[in] fallback  Value used when the field is nil
 *
 * @return Field value; raises a Lua error if it is not a boolean
 */
bool lua_display_field_bool(lua_State *L, int table, const char *field, bool fallback);

/**
 * @brief Read a string table field naming one of a NULL-terminated list of options
 *
 * @param[in] L         Lua state
 * @param[in] table     Stack index of the table
 * @param[in] field     Field name
 * @param[in] names     NULL-terminated option names
 * @param[in] fallback  Option index used when the field is nil, or -1 if the field is required
 *
 * @return Option index; raises a Lua error on an unknown name
 */
int lua_display_field_option(lua_State *L, int table, const char *field, const char *const names[], int fallback);

/**
 * @brief Check that a Lua value is a string naming one of a NULL-terminated list of options
 *
 * @param[in] L      Lua state
 * @param[in] index  Stack index
 * @param[in] name   Value name for errors
 * @param[in] names  NULL-terminated option names
 *
 * @return Option index; raises a Lua error otherwise
 */
int lua_display_check_option(lua_State *L, int index, const char *name, const char *const names[]);

/**
 * @brief Raise an error for an unknown option, property or method name
 *
 *        The message suggests the equivalent name when the unknown one is used by other drawing APIs, the
 *        closest accepted name when it looks like a typo, and lists the accepted names when list is true.
 *
 * @param[in] L        Lua state
 * @param[in] context  Object the name belongs to, used in the message
 * @param[in] kind     What the name is, such as "option" or "field"
 * @param[in] name     Unknown name
 * @param[in] allowed  NULL-terminated accepted names
 * @param[in] list     Whether to list every accepted name
 *
 * @return Never returns normally
 */
int lua_display_unknown_name(lua_State *L, const char *context, const char *kind, const char *name,
                             const char *const allowed[], bool list);

/**
 * @brief Check that every key of an option table is one of the accepted names
 *
 * @param[in] L        Lua state
 * @param[in] table    Stack index of the option table
 * @param[in] context  Call or object the options belong to, used in the error message
 * @param[in] allowed  NULL-terminated accepted names
 */
void lua_display_check_fields(lua_State *L, int table, const char *context, const char *const allowed[]);

/**
 * @brief Parse a color: a CSS color string or a packed 0xAARRGGBB integer
 *
 *        Strings accept #rgb, #rgba, #rrggbb, #rrggbbaa, rgb() and rgba() with comma or space separators,
 *        the CSS basic color names, orange and transparent.
 *
 * @param[in] L      Lua state
 * @param[in] index  Stack index
 * @param[in] name   Value name for errors
 *
 * @return Parsed color; raises a Lua error on invalid input
 */
canvas2d_color_t lua_display_check_color(lua_State *L, int index, const char *name);

/**
 * @brief Push the CSS serialization of a color: #rrggbb when opaque, rgba(r, g, b, a) otherwise
 *
 * @param[in] L      Lua state
 * @param[in] color  Color
 */
void lua_display_push_color(lua_State *L, canvas2d_color_t color);

/**
 * @brief Get the CanvasGradient at a stack index
 *
 * @param[in] L      Lua state
 * @param[in] index  Stack index
 *
 * @return Gradient, or NULL if the value is not a CanvasGradient
 */
lua_display_gradient_t *lua_display_test_gradient(lua_State *L, int index);

/**
 * @brief Push a new linear CanvasGradient
 *
 * @param[in] L   Lua state
 * @param[in] x0  Start X
 * @param[in] y0  Start Y
 * @param[in] x1  End X
 * @param[in] y1  End Y
 */
void lua_display_push_linear_gradient(lua_State *L, float x0, float y0, float x1, float y1);

/**
 * @brief Push a new radial CanvasGradient centered at (cx, cy)
 *
 * @param[in] L       Lua state
 * @param[in] cx      Center X
 * @param[in] cy      Center Y
 * @param[in] radius  Outer radius
 */
void lua_display_push_radial_gradient(lua_State *L, float cx, float cy, float radius);

/**
 * @brief Get the drawable gradient, rebuilding it after its stops changed
 *
 * @param[in,out] gradient  CanvasGradient
 *
 * @return Gradient, or NULL when it paints nothing: no stops or degenerate geometry
 */
const canvas2d_gradient_t *lua_display_gradient_resolve(lua_display_gradient_t *gradient);

/**
 * @brief Register the CanvasGradient metatable
 *
 * @param[in] L  Lua state
 */
void lua_display_paint_open(lua_State *L);

#ifdef __cplusplus
}
#endif
