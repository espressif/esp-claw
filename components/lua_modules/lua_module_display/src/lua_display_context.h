/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "canvas2d.h"
#include "lua.h"
#include "lua_display_image.h"
#include "lua_display_paint.h"
#include "lua_display_path.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUA_DISPLAY_CONTEXT_MT "display.CanvasRenderingContext2D"
#define LUA_DISPLAY_CONTEXT_METHODS_FIELD "__methods" /*!< Context metatable field holding the method table */

/**
 * @brief textAlign values, in the order of their names
 */
typedef enum {
    LUA_DISPLAY_ALIGN_START = 0,
    LUA_DISPLAY_ALIGN_END,
    LUA_DISPLAY_ALIGN_LEFT,
    LUA_DISPLAY_ALIGN_RIGHT,
    LUA_DISPLAY_ALIGN_CENTER,
} lua_display_text_align_t;

/**
 * @brief textBaseline values, in the order of their names
 */
typedef enum {
    LUA_DISPLAY_BASELINE_TOP = 0,
    LUA_DISPLAY_BASELINE_HANGING,
    LUA_DISPLAY_BASELINE_MIDDLE,
    LUA_DISPLAY_BASELINE_ALPHABETIC,
    LUA_DISPLAY_BASELINE_IDEOGRAPHIC,
    LUA_DISPLAY_BASELINE_BOTTOM,
} lua_display_text_baseline_t;

/**
 * @brief Font face loaded by display.loadFont(), defined by the text module
 */
typedef struct lua_display_font_t lua_display_font_t;

/**
 * @brief fillStyle or strokeStyle
 */
typedef struct {
    canvas2d_color_t color;           /*!< Color, used when gradient is NULL */
    lua_display_gradient_t *gradient; /*!< Gradient kept alive by a context user value, or NULL */
} lua_display_style_t;

/**
 * @brief Drawing state saved and restored with save() and restore()
 */
typedef struct {
    lua_display_style_t fill;                  /*!< fillStyle */
    lua_display_style_t stroke;                /*!< strokeStyle */
    float line_width;                          /*!< lineWidth, positive */
    float alpha;                               /*!< globalAlpha in [0, 1] */
    uint8_t alpha8;                            /*!< globalAlpha scaled to [0, 255] */
    canvas2d_cap_t cap;                        /*!< lineCap */
    canvas2d_join_t join;                      /*!< lineJoin */
    lua_display_font_t *font;                  /*!< Font face kept alive by a context user value, or NULL */
    int font_size;                             /*!< Font size in pixels */
    lua_display_text_align_t text_align;       /*!< textAlign */
    lua_display_text_baseline_t text_baseline; /*!< textBaseline */
    bool smoothing;                            /*!< imageSmoothingEnabled */
} lua_display_context_state_t;

/**
 * @brief CanvasRenderingContext2D userdata; one per canvas, owned by the canvas through a user value
 */
typedef struct {
    lua_display_context_state_t state;                       /*!< Current state */
    lua_display_context_state_t saved[CANVAS2D_STATE_DEPTH]; /*!< States pushed by save() */
    uint8_t depth;                                           /*!< Number of saved states */
    bool owner_is_screen;                                    /*!< owner is a screen, not an OffscreenCanvas */
    void *owner;                                             /*!< Canvas userdata, kept alive by user value 1 */
    lua_display_path_t path;                                 /*!< Current path */
    const lua_display_gradient_t *faded_source;              /*!< Gradient faded copies were made from */
    uint32_t faded_version;                                  /*!< Version of faded_source when faded was made */
    uint8_t faded_alpha;                                     /*!< globalAlpha faded was made with */
    canvas2d_gradient_t faded;                               /*!< Gradient with globalAlpha applied */
} lua_display_context_t;

/**
 * @brief Check that a Lua value is a context
 *
 * @param[in] L      Lua state
 * @param[in] index  Stack index
 *
 * @return Context; raises a Lua error otherwise
 */
lua_display_context_t *lua_display_check_context(lua_State *L, int index);

/**
 * @brief Get the canvas a context draws into
 *
 * @param[in] L    Lua state
 * @param[in] ctx  Context
 *
 * @return Canvas handle; raises a Lua error if the canvas is closed or a screen has no active frame
 */
canvas2d_handle_t lua_display_context_canvas(lua_State *L, lua_display_context_t *ctx);

/**
 * @brief Get the drawing canvas of the context at argument 1
 *
 * @param[in] L  Lua state
 *
 * @return Canvas handle; raises a Lua error as lua_display_context_canvas() does
 */
canvas2d_handle_t lua_display_check_canvas(lua_State *L);

/**
 * @brief Get the pixel format of the canvas of the context at argument 1
 *
 * @param[in] L  Lua state
 *
 * @return Pixel format; raises a Lua error if the canvas is closed
 */
canvas2d_format_t lua_display_target_format(lua_State *L);

/**
 * @brief Check whether a value is the canvas that owns the context at argument 1
 *
 * @param[in] L      Lua state
 * @param[in] index  Stack index of the value
 *
 * @return true if the value is the owning canvas
 */
bool lua_display_context_owns(lua_State *L, int index);

/**
 * @brief Resolve fillStyle or strokeStyle, lineWidth, lineCap, lineJoin and globalAlpha into a paint
 *
 *        A gradient in the result points into the context or a gradient it keeps alive; use the paint only
 *        within the current call.
 *
 * @param[in,out] ctx     Context
 * @param[in]     stroke  Use strokeStyle instead of fillStyle
 * @param[out]    paint   Resolved paint
 *
 * @return false when the paint draws nothing
 */
bool lua_display_context_paint(lua_display_context_t *ctx, bool stroke, canvas2d_paint_t *paint);

/**
 * @brief Get the current path of the context at a stack index
 *
 * @param[in] L      Lua state
 * @param[in] index  Stack index
 *
 * @return Current path; raises a Lua error if the value is not a context
 */
lua_display_path_t *lua_display_context_path(lua_State *L, int index);

/**
 * @brief canvas:getContext("2d"): push the context of a canvas, creating it on first use
 *
 *        The canvas caches its context in user value 1.
 *
 * @param[in] L                Lua state with the canvas at 1 and the context type at 2
 * @param[in] owner_is_screen  The canvas is a screen, not an OffscreenCanvas
 * @param[in] owner            Canvas userdata
 *
 * @return 1 Lua result
 */
int lua_display_context_get(lua_State *L, bool owner_is_screen, void *owner);

/**
 * @brief Forget the transform, clip, saved states and current path of a canvas's context
 *
 *        Called when a new frame resets the canvas state; style properties persist.
 *
 * @param[in] L            Lua state
 * @param[in] owner_index  Stack index of the canvas
 */
void lua_display_context_frame_reset(lua_State *L, int owner_index);

/**
 * @brief Register the context metatable
 *
 * @param[in] L            Lua state
 * @param[in] draw_source  Front-end image source drawer, or NULL
 */
void lua_display_context_open(lua_State *L, lua_display_draw_source_fn_t draw_source);

#ifdef __cplusplus
}
#endif
