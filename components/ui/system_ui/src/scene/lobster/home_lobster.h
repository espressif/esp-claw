/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "home_theme.h"
#include "lobster_playback.h"
#include "lvgl.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct system_ui_home_lobster_t *system_ui_home_lobster_handle_t;

esp_err_t system_ui_home_lobster_configure_locked(system_ui_home_lobster_handle_t *handle,
                                                  lv_obj_t *parent_tile,
                                                  uint32_t screen_w,
                                                  uint32_t screen_h,
                                                  int32_t top,
                                                  int32_t bottom,
                                                  int32_t pad,
                                                  const system_ui_home_theme_t *theme,
                                                  const lobster_playback_t *playback);
void system_ui_home_lobster_scroll_locked(system_ui_home_lobster_handle_t handle, bool moving);
void system_ui_home_lobster_set_hidden_locked(system_ui_home_lobster_handle_t handle, bool hidden);
void system_ui_home_lobster_render_locked(system_ui_home_lobster_handle_t handle,
                                          const lobster_playback_t *playback,
                                          int64_t now_us);
void system_ui_home_lobster_delete_locked(system_ui_home_lobster_handle_t *handle);
/* Free non-LVGL allocations after the owning display has already been torn down. */
void system_ui_home_lobster_release_detached(system_ui_home_lobster_handle_t *handle);

#if CONFIG_SYSTEM_UI_DIAGNOSTIC_LOG
void system_ui_home_lobster_reset_sample_locked(system_ui_home_lobster_handle_t handle);
#endif

#ifdef __cplusplus
}
#endif
