/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Screen input event kinds
 */
typedef enum {
    LUA_DISPLAY_EVENT_DOWN = 0, /*!< A touch point started */
    LUA_DISPLAY_EVENT_MOVE,     /*!< A touch point moved; consecutive moves of one point are merged */
    LUA_DISPLAY_EVENT_UP,       /*!< A touch point ended */
    LUA_DISPLAY_EVENT_TAP,      /*!< A single short touch that stayed in place */
    LUA_DISPLAY_EVENT_SWIPE,    /*!< A single quick touch that travelled far enough */
} lua_display_event_type_t;

/**
 * @brief One queued input event in screen coordinates
 */
typedef struct {
    lua_display_event_type_t type; /*!< Event kind */
    int id;                        /*!< Touch point id for down, move and up */
    int x, y;                      /*!< Position: the point for down, move and up, the start for tap and swipe */
    int dx, dy;                    /*!< Swipe travel from the start position */
} lua_display_event_t;

/**
 * @brief Input queue of one open screen
 *
 *        The display service feeds it from its UI task; the owning Lua job drains it.
 */
typedef struct lua_display_input_t *lua_display_input_handle_t;

/**
 * @brief Create an input queue and subscribe it to touch samples when touch exists
 *
 * @param[in]  width       Screen width in pixels, used to scale gesture thresholds
 * @param[in]  height      Screen height in pixels
 * @param[in]  touch       Whether the screen has touch input to observe
 * @param[out] ret_handle  Created input queue
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  ret_handle is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from display_service_add_touch_observer()
 */
esp_err_t lua_display_input_create(int width, int height, bool touch, lua_display_input_handle_t *ret_handle);

/**
 * @brief Unsubscribe from touch samples and free the queue
 *
 * @param[in] handle  Input queue, NULL is ignored
 */
void lua_display_input_delete(lua_display_input_handle_t handle);

/**
 * @brief Take the oldest queued event
 *
 * @param[in]  handle  Input queue
 * @param[out] event   Oldest event when one is queued
 *
 * @return
 *       - true   An event was taken
 *       - false  The queue is empty
 */
bool lua_display_input_pop(lua_display_input_handle_t handle, lua_display_event_t *event);

#ifdef __cplusplus
}
#endif
