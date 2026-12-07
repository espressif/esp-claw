/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "canvas2d.h"
#include "display_core.h"
#include "display_service.h"
#include "lauxlib.h"
#include "lua_display_image.h"
#include "lua_display_input.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUA_DISPLAY_SCREEN_MT "display.screen"
#define LUA_DISPLAY_SCREEN_USER_VALUES 1 /*!< Front ends create screens with this many user values: the context */

/**
 * @brief Screen userdata shared by the firmware and simulator front ends; create it with
 *        LUA_DISPLAY_SCREEN_USER_VALUES user values
 */
typedef struct {
    display_handle_t handle;                          /*!< Open display, or NULL once closed */
    display_service_session_handle_t pending_session; /*!< Session whose close failed during open rollback */
    lua_display_input_handle_t input;                 /*!< Input queue, or NULL once closed */
    int64_t last_begin_us;                            /*!< Time the previous frame began; 0 before the first */
    bool suspended;                                   /*!< A RAW call found drawing suspended by a system overlay */
} lua_display_screen_t;

/**
 * @brief Front-end hooks completing the shared display library
 */
typedef struct {
    const luaL_Reg *screen_metamethods;       /*!< Screen metamethods such as __gc and __close */
    const luaL_Reg *screen_methods;           /*!< Front-end screen methods such as close */
    const luaL_Reg *module_functions;         /*!< Front-end module functions such as open and status */
    lua_display_draw_source_fn_t draw_source; /*!< Image sources other than surfaces, or NULL */
} lua_display_frontend_t;

/**
 * @brief Check that argument 1 is an open screen
 *
 * @param[in] L  Lua state
 *
 * @return Screen userdata; raises a Lua error otherwise
 */
lua_display_screen_t *lua_display_check_screen(lua_State *L);

/**
 * @brief Check that display.open() got no arguments
 *
 * @param[in] L  Lua state; raises a Lua error if any argument was passed
 */
void lua_display_check_open_args(lua_State *L);

/**
 * @brief Create the display and input queue of a screen over an opened exclusive RAW session
 *
 *        Takes ownership of session: on failure it is closed, or kept in pending_session when closing fails.
 *
 * @param[in,out] screen   Screen with no display
 * @param[in]     session  Opened exclusive RAW session
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_NOT_SUPPORTED  The panel color depth is neither 16 nor 24 bits
 *       - Others                 Error from the display service, display_create() or the input queue
 */
esp_err_t lua_display_screen_start(lua_display_screen_t *screen, display_service_session_handle_t session);

/**
 * @brief Release the input queue and display of a screen; safe to call again after success
 *
 * @param[in,out] screen  Screen to stop
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from display_delete() or display_service_close(); the display stays attached
 */
esp_err_t lua_display_screen_stop(lua_display_screen_t *screen);

/**
 * @brief Sleep in short slices that stay responsive to cancellation, deadlines and os.exit
 *
 * @param[in] L   Lua state of a managed VM
 * @param[in] ms  Sleep duration in milliseconds; 0 only checks for cancellation
 *
 * @note Raises a Lua error once the job is asked to stop.
 */
void lua_display_sleep(lua_State *L, uint32_t ms);

/**
 * @brief Build the display module table on top of the stack
 *
 * @param[in] L         Lua state
 * @param[in] frontend  Front-end hooks; must outlive the Lua state
 */
void lua_display_open_library(lua_State *L, const lua_display_frontend_t *frontend);

#ifdef __cplusplus
}
#endif
